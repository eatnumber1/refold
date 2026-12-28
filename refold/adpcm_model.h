// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores sound that is packed as the PlayStation family has it (ADPCM of 4
// bits, also named VAG) in less, and gives back the same bytes.
//
// A frame says how its samples are scaled and which of five filters foresees
// them, and has 28 numbers for how wrong that was. The sound before it foresees
// better (refold/sound_channel.h), and so what each number is likely to be.
//
// This uses floating point as DESIGN.md, section 6.8, has it. Stored data
// depends on every number in the .cc file.
#ifndef REFOLD_ADPCM_MODEL_H_
#define REFOLD_ADPCM_MODEL_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/sound_model.h"

namespace refold {

inline constexpr size_t kAdpcmFrameBytes = 16;
inline constexpr size_t kAdpcmFrameSamples = 28;
// A chunk has no more frames than these, 1 MiB, so that a read of any of it
// takes some two seconds at most.
inline constexpr size_t kMostAdpcmFrames = size_t{1} << 16;

// `frames` may be any bytes, in whole frames. kFailedPrecondition if the
// processor's floating point is not what it has to be.
absl::StatusOr<std::string> WriteAdpcmChunk(
    std::span<const uint8_t> frames,
    SoundNumbers numbers = SoundNumbers::kExact);
// The bytes of `count` frames. Damaged data gives other ones.
absl::StatusOr<std::vector<uint8_t>> ReadAdpcmChunk(
    std::string_view chunk, size_t count,
    SoundNumbers numbers = SoundNumbers::kExact);

}  // namespace refold

#endif  // REFOLD_ADPCM_MODEL_H_
