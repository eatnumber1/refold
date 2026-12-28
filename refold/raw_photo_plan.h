// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a camera's raw file as the picture of its sensor (refold/sensor_pack.h)
// and the rest of it. A DNG may have the camera's own file inside, packed. That
// is then an object of its own, the same as if it lay beside the DNG, and the
// DNG's picture is made from the one in it.
#ifndef REFOLD_RAW_PHOTO_PLAN_H_
#define REFOLD_RAW_PHOTO_PLAN_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

struct RawPhotoFacts {
  // Those with a picture that has a record.
  uint64_t files = 0;
  // The pictures that are not compressed: how many bytes they had, and how many
  // their records have.
  uint64_t pictures = 0;
  uint64_t picture_bytes = 0;
  uint64_t record_bytes = 0;
  // Pictures that no record can have.
  uint64_t other_pictures = 0;

  // The pictures in tiles of lossless JPEG, and how many of them are made from
  // the original file inside the photo. The others have a record of their own,
  // which is counted above.
  uint64_t tiled_pictures = 0;
  uint64_t pictures_of_original = 0;
  // The tiles that are made from samples, and those that are stored as they
  // are.
  uint64_t made_tiles = 0;
  uint64_t kept_tiles = 0;

  // The original files that Adobe's programs put into a DNG, how many bytes
  // they have, how many were packed, and how many it takes to pack them again.
  uint64_t originals = 0;
  uint64_t original_bytes = 0;
  uint64_t original_packed_bytes = 0;
  uint64_t original_record_bytes = 0;
  // Those that do not unpack.
  uint64_t other_originals = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. nullopt if it is no TIFF and
// no photo of a Lytro camera, or has no picture that a record can have.
// `scratch` is as in ObjectPlan, and `plan_inner` plans the file inside.
absl::StatusOr<std::optional<ObjectPlan>> PlanRawPhoto(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    RawPhotoFacts &facts);

}  // namespace refold

#endif  // REFOLD_RAW_PHOTO_PLAN_H_
