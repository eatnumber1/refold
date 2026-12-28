// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores sound that is packed as CRI ADX, which games for many machines have,
// in less, and gives back the same bytes.
//
// A frame has 18 bytes: a step, and 32 numbers of 4 bits that say by how many
// steps a filter was wrong of each sample. The filter is the same for a whole
// sound. Two channels take turns. For the rest see refold/adpcm_model.h.
#ifndef REFOLD_ADX_MODEL_H_
#define REFOLD_ADX_MODEL_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/sound_model.h"

namespace refold {

inline constexpr size_t kAdxFrameBytes = 18;
inline constexpr size_t kAdxFrameSamples = 32;
// About 1 MiB, as kMostAdpcmFrames.
inline constexpr size_t kMostAdxFrames = 58'000;

struct AdxFormat {
  // 1 or 2.
  uint32_t channels = 1;
  // Of the last sample and of the one before it, in 4096ths.
  int16_t last = 0;
  int16_t before = 0;
  auto operator<=>(const AdxFormat &) const = default;
};

// `frames` may be any bytes, in whole frames, as many of each channel.
// kFailedPrecondition if the processor's floating point is not what it has to
// be.
absl::StatusOr<std::string> WriteAdxChunk(
    const AdxFormat &format, std::span<const uint8_t> frames,
    SoundNumbers numbers = SoundNumbers::kExact);
// The bytes of `count` frames. Damaged data gives other ones.
absl::StatusOr<std::vector<uint8_t>> ReadAdxChunk(
    const AdxFormat &format, std::string_view chunk, size_t count,
    SoundNumbers numbers = SoundNumbers::kExact);

}  // namespace refold

#endif  // REFOLD_ADX_MODEL_H_
