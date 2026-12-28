// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Samples of sound, made again from a record that takes much less
// (refold/sound_model.h). What else is in a file does not matter here.
#ifndef REFOLD_SOUND_PACK_H_
#define REFOLD_SOUND_PACK_H_

#include <cstddef>
#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

inline constexpr size_t kSoundSampleBytes = 2;

struct SoundPackOptions {
  // How many samples of each channel a chunk has; the last may have up to half
  // as many more. This is no part of how chunks are stored. A read makes a
  // whole chunk, and each chunk learns anew: with half of it, music takes up to
  // 1% more. Of a CD it is 12 seconds.
  size_t chunk_frames = size_t{1} << 19;
  // For DeepSoundFunction() and not SoundFunction(): a few percent smaller, and
  // some ten times slower both ways (refold/sound_deep_model.h).
  bool is_deep = false;
};
// For the deep archive. Of most songs that is all in one chunk, of a CD it is
// three minutes. A chunk takes some 40 bytes of memory for each frame.
inline constexpr SoundPackOptions kDeepSound = {.chunk_frames = size_t{1} << 23,
                                                .is_deep = true};

// Writes the record of `sound` to `out`, an empty file. The samples are of 16
// bits, the lower byte first, of all channels in turn. False if it is none that
// a record can have. Then what is in `out` is of no use.
absl::StatusOr<bool> WriteSound(const SoundPackOptions &options,
                                const Bytes &sound, size_t channels,
                                const bedrock::FileDescriptor &out);

// "sound": the samples, from the record. It has no parameters.
std::shared_ptr<const Function> SoundFunction();
// "sound-deep": the same for the deep archive, from its own record.
std::shared_ptr<const Function> DeepSoundFunction();

}  // namespace refold

#endif  // REFOLD_SOUND_PACK_H_
