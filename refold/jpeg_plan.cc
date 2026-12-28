// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_plan.h"

#include <cstdint>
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
#include "refold/jpeg_pack.h"
#include "refold/jpeg_writer.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {
namespace {

// One byte of so many has to be saved.
constexpr uint64_t kLeastShare = 1000;

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanJpeg(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    JpegFacts &facts) {
  JpegPackFacts packed;
  std::shared_ptr<const Bytes> record;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> rest,
      scratch->MakeFile(
          [&](const bedrock::FileDescriptor &rest_file) -> absl::Status {
            ASSIGN_OR_RETURN(
                record, scratch->MakeFile([&](const bedrock::FileDescriptor &
                                                  record_file) -> absl::Status {
                  ASSIGN_OR_RETURN(
                      packed, WriteJpegPack({}, *file, rest_file, record_file));
                  return absl::OkStatus();
                }));
            return absl::OkStatus();
          }));
  if (packed.scan_bytes <= packed.record_bytes + file->size() / kLeastShare) {
    return std::nullopt;
  }
  ++facts.files;
  facts.pictures += packed.pictures;
  facts.scan_bytes += packed.scan_bytes;
  facts.record_bytes += packed.record_bytes;
  ObjectPlan plan(scratch);
  // A photo may have a film behind it, and a PDF has text.
  const Content content = {.name = "rest", .bytes = rest, .has_gaps = true};
  ASSIGN_OR_RETURN(ObjectId rest_id,
                   PlanContents(plan, std::span(&content, 1), plan_inner));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(std::move(record)));
  RETURN_IF_ERROR(plan.Make({.function = JpegPackFunction(),
                             .parameters = "",
                             .inputs = {rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
