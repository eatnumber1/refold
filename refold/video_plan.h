// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a file with video as the rest of it and a record of its slices
// (refold/h264_pack.h).
#ifndef REFOLD_VIDEO_PLAN_H_
#define REFOLD_VIDEO_PLAN_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

struct VideoFacts {
  uint64_t files = 0;
  // The slices that are in records, how many bytes they had, and how many the
  // records have.
  uint64_t slices = 0;
  uint64_t slice_bytes = 0;
  uint64_t record_bytes = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. For the deep archive it is the smaller
// one of the two that H264PackWriter can write. nullopt if no H.264 is found in
// it that a record can have. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanVideo(
    const std::shared_ptr<const Bytes> &file, Mode mode,
    const std::shared_ptr<Scratch> &scratch, VideoFacts &facts);

}  // namespace refold

#endif  // REFOLD_VIDEO_PLAN_H_
