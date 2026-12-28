// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a GameCube disc, as an image or as a GCZ, as its data and what it takes
// to make the same file of it (gamecube_disc.h, gcz.h). The images of one disc
// become the same objects but for a few small ones, so a store that has one of
// them needs little more for the next.
#ifndef REFOLD_GAMECUBE_PLAN_H_
#define REFOLD_GAMECUBE_PLAN_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Of a file and of the containers inside it.
struct GameCubeFacts {
  uint64_t discs = 0;
  // Of them, those that are in a GCZ.
  uint64_t gczs = 0;
  // Of the images: what is made by the generator of padding, and what is one
  // byte repeated.
  uint64_t padding_bytes = 0;
  uint64_t filled_bytes = 0;
  // Of the GCZs, how many blocks they have and how many of those zlib does not
  // make again.
  uint64_t gcz_blocks = 0;
  uint64_t kept_gcz_blocks = 0;
  // Discs and GCZs that no plan was made for: the image has too many pieces or
  // is too large, or the GCZ is cut short or has something else in it.
  uint64_t unplanned = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. nullopt if it is neither, and for one
// that counts as unplanned. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanGameCube(const Bytes &file,
                                                       Scratch &scratch,
                                                       GameCubeFacts &facts);

}  // namespace refold

#endif  // REFOLD_GAMECUBE_PLAN_H_
