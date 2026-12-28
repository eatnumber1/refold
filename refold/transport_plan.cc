// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/transport_plan.h"

#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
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

// nullopt if there is no video.
absl::StatusOr<std::optional<Parts>> TakeApart(const Bytes &file,
                                               Scratch &scratch) {
  Parts parts;
  bool is_done = false;
  auto write = [&](const File &video, const File &rest,
                   const File &record) -> absl::Status {
    ASSIGN_OR_RETURN(is_done,
                     WriteTransportParts({}, file, video, rest, record));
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

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanTransport(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts) {
  ASSIGN_OR_RETURN(bool is_transport, IsTransportStream(*file));
  if (!is_transport) return std::nullopt;
  ASSIGN_OR_RETURN(std::optional<Parts> parts, TakeApart(*file, *scratch));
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
    ASSIGN_OR_RETURN(video_id, plan.Keep(parts->video));
  }
  // The rest is mostly sound, which is packed already.
  ASSIGN_OR_RETURN(ObjectId rest_id, plan.Keep(parts->rest));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(parts->record));
  RETURN_IF_ERROR(plan.Make({.function = TransportStreamFunction(),
                             .parameters = "",
                             .inputs = {video_id, rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
