// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans to store samples of sound, whatever they are in, as a record
// (refold/sound_pack.h).
#ifndef REFOLD_SOUND_PLAN_H_
#define REFOLD_SOUND_PLAN_H_

#include <cstddef>
#include <memory>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// `sound` is as Content::sound_channels has it (refold/contents.h). It is
// packed instead if that is smaller, and always if no record can have it.
absl::StatusOr<ObjectPlan> PlanSound(const std::shared_ptr<const Bytes> &sound,
                                     size_t channels, Mode mode,
                                     const std::shared_ptr<Scratch> &scratch);

}  // namespace refold

#endif  // REFOLD_SOUND_PLAN_H_
