// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/transport_plan.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/program_stream_pack.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/transport_pack.h"

namespace refold {
namespace {

using File = bedrock::FileDescriptor;

struct Parts {
  std::shared_ptr<const Bytes> video;
  std::shared_ptr<const Bytes> rest;
  std::shared_ptr<const Bytes> record;
};

// Writes the video, the rest and the record. False if there is no video.
using WriteParts = absl::FunctionRef<absl::StatusOr<bool>(
    const File &video, const File &rest, const File &record)>;

// nullopt if there is no video.
absl::StatusOr<std::optional<Parts>> TakeApart(WriteParts write_parts,
                                               Scratch &scratch) {
  Parts parts;
  bool is_done = false;
  auto write = [&](const File &video, const File &rest,
                   const File &record) -> absl::Status {
    ASSIGN_OR_RETURN(is_done, write_parts(video, rest, record));
    return absl::OkStatus();
  };
  auto with_two = [&](const File &video, const File &rest) -> absl::Status {
    ASSIGN_OR_RETURN(parts.record, scratch.MakeFile([&](const File &record) {
      return write(video, rest, record);
    }));
    return absl::OkStatus();
  };
  auto with_one = [&](const File &video) -> absl::Status {
    ASSIGN_OR_RETURN(parts.rest, scratch.MakeFile([&](const File &rest) {
      return with_two(video, rest);
    }));
    return absl::OkStatus();
  };
  ASSIGN_OR_RETURN(parts.video, scratch.MakeFile(with_one));
  if (!is_done) return std::nullopt;
  return parts;
}

// Streams are packed already, but some are filled up with zeros, and others
// have much that is the same.
absl::StatusOr<ObjectId> Pack(const std::shared_ptr<const Bytes> &bytes,
                              ObjectPlan &plan) {
  uint64_t size = bytes->size();
  return plan.Pack(bytes, std::span(&size, 1));
}

// `function` makes the file from the parts.
absl::StatusOr<std::optional<ObjectPlan>> PlanParts(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts, WriteParts write_parts,
    std::shared_ptr<const Function> function) {
  ASSIGN_OR_RETURN(std::optional<Parts> parts,
                   TakeApart(write_parts, *scratch));
  if (!parts.has_value()) return std::nullopt;
  ++facts.files;
  facts.header_bytes +=
      file->size() - parts->video->size() - parts->rest->size();
  facts.record_bytes += parts->record->size();
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(ObjectId video_id, IdOf(*parts->video));
  const Content video = {.name = "video", .bytes = parts->video};
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> inner,
                   plan_inner(std::span(&video, 1)));
  if (inner.has_value() && inner->IsBetterThan(parts->video->size())) {
    plan.Add(*std::move(inner));
  } else {
    ASSIGN_OR_RETURN(video_id, Pack(parts->video, plan));
  }
  // There may be other videos, whose slices lie in one piece if they are short.
  // Most of it may be sound, or nothing, which is packed in less.
  const Content rest = {.name = "rest", .bytes = parts->rest};
  ASSIGN_OR_RETURN(inner, plan_inner(std::span(&rest, 1)));
  ObjectPlan packed(scratch);
  ASSIGN_OR_RETURN(ObjectId rest_id, Pack(parts->rest, packed));
  if (inner.has_value() && inner->IsBetterThan(packed.stored_bytes())) {
    plan.Add(*std::move(inner));
    ASSIGN_OR_RETURN(rest_id, IdOf(*parts->rest));
  } else {
    plan.Add(std::move(packed));
  }
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(parts->record));
  RETURN_IF_ERROR(plan.Make({.function = std::move(function),
                             .parameters = "",
                             .inputs = {video_id, rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanTransport(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts) {
  ASSIGN_OR_RETURN(bool is_transport, IsTransportStream(*file));
  if (!is_transport) return std::nullopt;
  auto write = [&](const File &video, const File &rest, const File &record) {
    return WriteTransportParts({}, *file, video, rest, record);
  };
  return PlanParts(file, scratch, plan_inner, facts, write,
                   TransportStreamFunction());
}

absl::StatusOr<std::optional<ObjectPlan>> PlanProgramStream(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts) {
  auto write = [&](const File &video, const File &rest, const File &record) {
    return WriteProgramStreamParts({}, *file, video, rest, record);
  };
  return PlanParts(file, scratch, plan_inner, facts, write,
                   ProgramStreamFunction());
}

}  // namespace refold
