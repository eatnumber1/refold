// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the records that sound is made again from (refold/sound_pack.h). What
// else is in a file does not matter here. Nothing that reads a record uses
// this, so how the chunks and their settings are chosen may change at any time.
#ifndef REFOLD_SOUND_WRITER_H_
#define REFOLD_SOUND_WRITER_H_

#include <cstddef>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"

namespace refold {

struct SoundPackOptions {
  // How many samples of each channel a chunk has; the last may have up to half
  // as many more. This is no part of how chunks are stored. A read makes a
  // whole chunk, and each chunk learns anew: with twice as much, music takes up
  // to 1% less. Of a CD it is 6 seconds.
  size_t chunk_frames = size_t{1} << 18;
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
absl::StatusOr<bool> WriteSound(Computing &computing,
                                const SoundPackOptions &options,
                                const Bytes &sound, size_t channels,
                                const bedrock::FileDescriptor &out);

}  // namespace refold

#endif  // REFOLD_SOUND_WRITER_H_
