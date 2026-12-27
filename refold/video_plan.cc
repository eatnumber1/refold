// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/video_plan.h"

#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/h264_pack.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/video_pack.h"

namespace refold {

absl::StatusOr<std::optional<ObjectPlan>> PlanVideo(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, VideoFacts &facts) {
  ASSIGN_OR_RETURN(bool has_h264, HasH264(*file));
  if (!has_h264) return std::nullopt;
  H264PackWriter::Written written;
  std::shared_ptr<const Bytes> record;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> rest,
      scratch->MakeFile(
          [&](const bedrock::FileDescriptor &rest_file) -> absl::Status {
            ASSIGN_OR_RETURN(
                record,
                scratch->MakeFile(
                    [&](const bedrock::FileDescriptor &out) -> absl::Status {
                      H264PackWriter writer({}, rest_file, out);
                      RETURN_IF_ERROR(PackVideo(*file, {}, writer).status());
                      ASSIGN_OR_RETURN(written, writer.Finish());
                      return absl::OkStatus();
                    }));
            return absl::OkStatus();
          }));
  if (written.slices == 0) return std::nullopt;
  ++facts.files;
  facts.slices += written.slices;
  facts.slice_bytes += written.slice_bytes;
  facts.record_bytes += written.record;
  // The rest is mostly sound, which is packed already.
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(ObjectId rest_id, plan.Keep(rest));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(record));
  RETURN_IF_ERROR(plan.Make({.function = H264PackFunction(),
                             .parameters = "",
                             .inputs = {rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
