// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Samples of sound, made again from a record that takes much less
// (refold/sound_model.h), which refold/sound_writer.h writes.
#ifndef REFOLD_SOUND_PACK_H_
#define REFOLD_SOUND_PACK_H_

#include <cstddef>
#include <memory>

#include "refold/core/pieces.h"

namespace refold {

inline constexpr size_t kSoundSampleBytes = 2;

// "sound": the samples, from the record. It has no parameters.
std::shared_ptr<const Function> SoundFunction();
// "sound-deep": the same for the deep archive, from its own record.
std::shared_ptr<const Function> DeepSoundFunction();

}  // namespace refold

#endif  // REFOLD_SOUND_PACK_H_
