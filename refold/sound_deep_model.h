// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores samples of sound for the deep archive, where only the size counts: a
// few percent smaller than refold/sound_model.h does, and many times slower.
//
// Four models foresee each sample, each with weights that are solved for and
// long filters after them, which differ in how far they look back and how fast
// they forget. Three of them copy what was left of like stretches from long
// before. What they say is put together, and DeepCoder mixes what each thinks
// of every choice that the sample is written as.
//
// This uses floating point as DESIGN.md, section 6.8, has it. Stored data
// depends on every number in the .cc file, and on the order in which they are
// added.
#ifndef REFOLD_SOUND_DEEP_MODEL_H_
#define REFOLD_SOUND_DEEP_MODEL_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/sound_model.h"

namespace refold {

// As WriteSoundChunk and ReadSoundChunk, which cannot read each other's.
absl::StatusOr<std::string> WriteDeepSoundChunk(
    const SoundSettings &settings, size_t channels,
    std::span<const int16_t> samples,
    SoundNumbers numbers = SoundNumbers::kExact);
absl::StatusOr<std::vector<int16_t>> ReadDeepSoundChunk(
    std::string_view chunk, size_t channels, size_t frames,
    SoundNumbers numbers = SoundNumbers::kExact);

}  // namespace refold

#endif  // REFOLD_SOUND_DEEP_MODEL_H_
