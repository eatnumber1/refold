// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores samples of sound in much less than they take, and gives them back
// exactly. Each sample is foreseen from those before it, and only how wrong
// that was is written.
//
// What foresees learns from each sample after it: the weights of the latest
// samples, and of like stretches from long before, are solved for (least
// squares); then three long filters look for what is left. The reader does all
// of this again, so it takes about as long as the writer. Where the like
// stretches are, only the writer looks for (refold/sound_matches.h).
//
// This uses floating point as DESIGN.md, section 6.8, has it. Stored data
// depends on every number in the .cc file, and on the order in which they are
// added.
#ifndef REFOLD_SOUND_MODEL_H_
#define REFOLD_SOUND_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace refold {

// Sound of one channel or two, of any rate.
inline constexpr size_t kMostSoundChannels = 2;
// A chunk may have so many samples of each channel.
inline constexpr size_t kMostSoundFrames = size_t{1} << 24;

// So many samples of a channel in a row are like up to kSoundMatches stretches
// before them.
inline constexpr size_t kSoundBlock = 2'048;
inline constexpr size_t kSoundMatches = 4;
// How far after its place in the stretch a sample may be looked at, so a
// stretch is farther back than that.
inline constexpr size_t kSoundMatchReach = 3;
// How many samples back each stretch is, the best first. 0 if there is none,
// and then the others are 0 too.
using SoundMatches = std::array<uint32_t, kSoundMatches>;

struct SoundSettings {
  // How slowly the weights forget, as one of kSoundKeeps.
  uint32_t keep = 0;
  // Of each channel, those of its blocks. All blocks that are missing have
  // none.
  std::array<std::vector<SoundMatches>, kMostSoundChannels> matches;
};
inline constexpr uint32_t kSoundKeeps = 4;

// Which floating point does the work: the processor's or, a hundred times
// slower, one of integers alone. Both write and read the same.
enum class SoundNumbers { kExact, kSoft };

// `samples` are of all channels in turn. kFailedPrecondition if the processor's
// floating point is not what it has to be.
absl::StatusOr<std::string> WriteSoundChunk(
    const SoundSettings &settings, size_t channels,
    std::span<const int16_t> samples,
    SoundNumbers numbers = SoundNumbers::kExact);
// kDataLoss if it is damaged in a way that shows. Otherwise damaged data gives
// other samples.
absl::StatusOr<std::vector<int16_t>> ReadSoundChunk(
    std::string_view chunk, size_t channels, size_t frames,
    SoundNumbers numbers = SoundNumbers::kExact);

// For who looks for the settings: how wrong each sample of a channel is
// foreseen with these.
absl::StatusOr<std::array<std::vector<float>, kMostSoundChannels>> SoundErrors(
    const SoundSettings &settings, size_t channels,
    std::span<const int16_t> samples);

}  // namespace refold

#endif  // REFOLD_SOUND_MODEL_H_
