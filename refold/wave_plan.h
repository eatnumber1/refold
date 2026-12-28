// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans to store a WAVE file as its samples, in the form for sound, and the
// rest of it.
#ifndef REFOLD_WAVE_PLAN_H_
#define REFOLD_WAVE_PLAN_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

struct WaveFacts {
  uint64_t files = 0;
  uint64_t sample_bytes = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. nullopt if it is no WAVE file, or one
// whose samples have no form of their own: they have other than 16 bits, or
// more than two channels. `plan_sound` is as for PlanContents, and is given the
// samples. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanWave(const Bytes &file,
                                                   Scratch &scratch,
                                                   ContainerPlanner plan_sound,
                                                   WaveFacts &facts);

}  // namespace refold

#endif  // REFOLD_WAVE_PLAN_H_
