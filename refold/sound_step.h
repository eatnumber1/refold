// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a sample of sound is written, once it is foreseen (refold/sound_model.h),
// step by step. It is apart so that it can be proven
// (refold/core/proof/sound_step_proof.cc).
//
// Everything is done in integers that cannot overflow. Stored data depends on
// every number in here.
#ifndef REFOLD_SOUND_STEP_H_
#define REFOLD_SOUND_STEP_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace refold {

inline constexpr int32_t kLeastSound = -32'768;
inline constexpr int32_t kMostSound = 32'767;

// What a sample is foreseen as, in quarters, from 4 * kLeastSound to
// 4 * kMostSound.
class SoundGuess {
 public:
  constexpr explicit SoundGuess(int32_t quarters)
      : quarters_(std::clamp(quarters, 4 * kLeastSound, 4 * kMostSound)) {}

  constexpr int32_t quarters() const { return quarters_; }
  constexpr int32_t nearest() const { return (quarters_ + 2) >> 2; }
  // How much more it was than the nearest, plus two quarters: 0 to 3.
  constexpr uint32_t rest() const {
    return static_cast<uint32_t>(quarters_ + 2) & 3;
  }
  // How wrong it was of this sample, in quarters.
  constexpr uint32_t ErrorOf(int32_t sample) const {
    int32_t more = 4 * sample - quarters_;
    return static_cast<uint32_t>(more < 0 ? -more : more);
  }

 private:
  int32_t quarters_;
};
inline constexpr uint32_t kMostSoundError = 4 * 65'535;

// How wrong guesses were lately, in 256ths of a sample.
class SoundError {
 public:
  static constexpr uint32_t kFirst = 30 << 8;

  // `rate`, of 65,536, is how much one error counts.
  constexpr explicit SoundError(uint32_t rate, uint32_t value = kFirst)
      : rate_(rate), value_(value) {}

  constexpr uint32_t value() const { return value_; }
  // `quarters` is as SoundGuess::ErrorOf has it.
  constexpr void Learn(uint32_t quarters) {
    uint32_t error = quarters << 6;
    bool is_more = error > value_;
    uint32_t way = is_more ? error - value_ : value_ - error;
    auto move = static_cast<uint32_t>((uint64_t{way} * rate_) >> 16);
    value_ = is_more ? value_ + move : value_ - move;
  }

 private:
  uint32_t rate_;
  uint32_t value_;
};
// From the shortest memory to the longest.
inline constexpr std::array<uint32_t, 4> kSoundErrorRates = {8'000, 2'000, 400,
                                                             52};

// Of an error, as a SoundError has it, one of so many steps of an eighth of an
// octave.
inline constexpr uint32_t kSoundScales = 160;
constexpr uint32_t SoundScaleOf(uint32_t error) {
  // From an eighth of a sample on; below that it says little.
  uint32_t more = (error >> 3) + 4;
  auto octave = static_cast<uint32_t>(std::bit_width(more)) - 1;
  uint32_t eighth = octave >= 3 ? more >> (octave - 3) : more << (3 - octave);
  return std::min((octave - 2) * 8 + (eighth & 7), kSoundScales - 1);
}

// Of how many bits the steps are in which the distance from what was foreseen
// is written: the least of which 1.4 steps are no less than the error.
constexpr uint32_t SoundStepBits(uint32_t scale) {
  // 32 * 1.4 is about 45, which is scale 27.
  constexpr uint32_t kFirst = 28;
  return scale < kFirst ? 0 : (scale - kFirst) / 8 + 1;
}
inline constexpr uint32_t kMostSoundStepBits = SoundStepBits(kSoundScales - 1);

// How far a sample is from the nearest one that was foreseen: from 0 upwards on
// either side.
struct SoundDistance {
  bool is_less = false;
  uint32_t away = 0;
};

constexpr SoundDistance SoundDistanceOf(int32_t sample, int32_t foreseen) {
  bool is_less = sample < foreseen;
  return {.is_less = is_less,
          .away = static_cast<uint32_t>(is_less ? foreseen - 1 - sample
                                                : sample - foreseen)};
}
constexpr int32_t SoundSampleAt(const SoundDistance &distance,
                                int32_t foreseen) {
  // Damaged data may say anything.
  auto away = static_cast<int32_t>(distance.away & 0xFFFF);
  return static_cast<int16_t>(distance.is_less ? foreseen - 1 - away
                                               : foreseen + away);
}

// The choices that a distance is written as.
//
// `coder` has Bit(bit, node), which says what the choice is by a number below
// kSoundNodes, and Plain(value, count) for the lowest `count` bits, of which
// nothing is foreseen. Both return what they are given when they write, and
// what was written when they read.
inline constexpr uint32_t kSoundNodes = 64;
inline constexpr uint32_t kMostSoundSteps = 20;
inline constexpr uint32_t kSoundDistanceBits = 16;
// Up to steps of so many bits, one side may be likelier than the other.
inline constexpr uint32_t kMostSidedStepBits = 2;

template <typename Coder>
constexpr SoundDistance CodeSoundDistance(Coder &coder,
                                          const SoundDistance &distance,
                                          uint32_t step_bits) {
  bool is_less = step_bits <= kMostSidedStepBits
                     ? coder.Bit(distance.is_less, 0)
                     : coder.Plain(distance.is_less ? 1 : 0, 1) != 0;
  uint32_t side = is_less && step_bits <= kMostSidedStepBits ? 1 : 0;
  uint32_t away = distance.away;
  uint32_t steps = 0;
  while (steps < kMostSoundSteps &&
         coder.Bit((away >> step_bits) > steps, 2 + 2 * steps + side)) {
    ++steps;
  }
  if (steps == kMostSoundSteps) {
    return {.is_less = is_less, .away = coder.Plain(away, kSoundDistanceBits)};
  }
  uint32_t coded = steps;
  uint32_t left = step_bits;
  // The first two bits below a step can be foreseen a little.
  bool half = false;
  if (left > 0) {
    --left;
    half =
        coder.Bit((away >> left & 1) != 0, 44 + 2 * std::min(steps, 3U) + side);
    coded = coded << 1 | (half ? 1U : 0U);
  }
  if (left > 0) {
    --left;
    bool quarter = coder.Bit((away >> left & 1) != 0,
                             52 + (steps > 0 ? 4 : 0) + (half ? 2 : 0) + side);
    coded = coded << 1 | (quarter ? 1U : 0U);
  }
  if (left > 0) coded = coded << left | coder.Plain(away, left);
  return {.is_less = is_less, .away = coded};
}

}  // namespace refold

#endif  // REFOLD_SOUND_STEP_H_
