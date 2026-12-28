// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Looks for what sound says again: a drum that is struck twice, or a passage
// that was copied. Only what is stored takes part in what comes back, so all in
// here may change at any time.
#ifndef REFOLD_SOUND_MATCHES_H_
#define REFOLD_SOUND_MATCHES_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/statusor.h"
#include "refold/sound_model.h"

namespace refold {

// Those settings with which the samples, of all channels in turn, are foreseen
// best.
absl::StatusOr<SoundSettings> FitSound(size_t channels,
                                       std::span<const int16_t> samples);

}  // namespace refold

#endif  // REFOLD_SOUND_MATCHES_H_
