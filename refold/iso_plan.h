// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans the image of a data disc as its files, each in the best form for what
// it is, and what lies between them (refold/iso_image.h).
#ifndef REFOLD_ISO_PLAN_H_
#define REFOLD_ISO_PLAN_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Of a file and of the containers inside it.
struct IsoFacts {
  uint64_t images = 0;
  uint64_t files = 0;
  uint64_t file_bytes = 0;
};

// The plan makes the object that has the bytes of `image`. Whether that is any
// smaller is for the caller to look at. If the whole image packs smaller than
// its files do, it is that. nullopt if it is no ISO 9660 image with files.
// `plan_file` is asked about each file. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanIso(const Bytes &image,
                                                  Scratch &scratch,
                                                  ContainerPlanner plan_file,
                                                  IsoFacts &facts);

}  // namespace refold

#endif  // REFOLD_ISO_PLAN_H_
