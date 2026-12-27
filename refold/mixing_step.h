// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of MixingCoder, bit by bit: what counters and weights say of a
// bit, and what they learn from it. It is apart from the coder so that it can
// be proven (refold/core/proof/mixing_step_proof.cc).
//
// Everything is done in integers that cannot overflow, by loops of a fixed
// length over numbers of 16 bits, which a compiler turns into vector
// instructions. So the results are the same on every machine, and there is no
// second version for some of them.
//
// Stored data depends on every number in here.
#ifndef REFOLD_MIXING_STEP_H_
#define REFOLD_MIXING_STEP_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace refold {

// The upper half of a product.
constexpr int16_t HighHalf(int16_t a, int16_t b) {
  return static_cast<int16_t>((int32_t{a} * b) >> 16);
}
constexpr uint16_t HighHalf(uint16_t a, uint16_t b) {
  return static_cast<uint16_t>((uint32_t{a} * b) >> 16);
}

// How often a bit was 1: over all the time (`slow`) and lately (`fast`), of
// 65,536, and how many bits there were. It fits in 32 bits, so 16 of them share
// a line of the processor's cache.
class MixingCounter {
 public:
  static constexpr uint32_t kMostCount = 255;

  constexpr MixingCounter() = default;
  constexpr MixingCounter(uint16_t slow, uint16_t fast, uint32_t count)
      : bits_(uint32_t{slow} >> 2 << 18 | uint32_t{fast} >> 6 << 8 |
              std::min(count, kMostCount)) {}

  // Only their highest 14 and 10 bits are kept.
  constexpr uint16_t slow() const {
    return static_cast<uint16_t>(bits_ >> 18 << 2);
  }
  constexpr uint16_t fast() const {
    return static_cast<uint16_t>((bits_ >> 8 & 1023) << 6);
  }
  constexpr uint32_t count() const { return bits_ & kMostCount; }

 private:
  // Nothing was seen, and both chances are a half.
  uint32_t bits_ = 1U << 31 | 1U << 17;
};
static_assert(sizeof(MixingCounter) == 4);

// The counters of one bit, or what one of their fields says. 16 are three more
// than there may be, so that vectors are full.
inline constexpr size_t kMixingLanes = 16;
template <class Number>
struct alignas(2 * kMixingLanes) MixingLanes {
  std::array<Number, kMixingLanes> at = {};
};

struct MixingCounters {
  MixingLanes<uint16_t> slow;
  MixingLanes<uint16_t> fast;
  // How far each moves with this bit, of 65,536.
  MixingLanes<uint16_t> slow_rate;
  MixingLanes<uint16_t> fast_rate;
};

// Of each counter two opinions, first those of all slow ones: logits, which are
// smaller if the counter saw little. They are at least -2048 and at most 2047.
struct alignas(64) MixingOpinions {
  std::array<int16_t, 2 * kMixingLanes> at = {};
};
// How much each opinion counts, of 16,384.
struct alignas(64) MixingWeights {
  static constexpr int kBits = 14;
  std::array<int16_t, 2 * kMixingLanes> at = {};
};

// From how many bits a counter says all that it has to say.
inline constexpr uint32_t kMixingSureCount = 8;

struct MixingRates {
  // By how many bits a counter saw: 65,536 / (n + 1.6), and 65,536 / (n + 2)
  // but at least 7,000.
  std::array<uint16_t, MixingCounter::kMostCount + 1> slow = {};
  std::array<uint16_t, MixingCounter::kMostCount + 1> fast = {};
  // How much of its logits it says, of 4,096.
  std::array<int16_t, MixingCounter::kMostCount + 1> slow_part = {};
  std::array<int16_t, MixingCounter::kMostCount + 1> fast_part = {};
};

constexpr MixingRates MakeMixingRates() {
  MixingRates rates;
  for (uint32_t n = 0; n <= MixingCounter::kMostCount; ++n) {
    rates.slow[n] = static_cast<uint16_t>(655'360 / (10 * n + 16));
    rates.fast[n] = static_cast<uint16_t>(std::max(7'000U, 65'536 / (n + 2)));
    uint32_t sure = std::min(n, kMixingSureCount) * 4'096 / kMixingSureCount;
    rates.slow_part[n] = static_cast<int16_t>(1'024 + 3 * sure / 4);
    rates.fast_part[n] = static_cast<int16_t>(sure);
  }
  return rates;
}
inline constexpr MixingRates kMixingRates = MakeMixingRates();

// The logit that a counter's opinion is, of its chance's `logit` times 16.
constexpr int16_t Opinion(int16_t logit, int16_t part) {
  return HighHalf(logit, part);
}

// An opinion with its weight: at most this, up or down.
inline constexpr int32_t kMostWeighed = 1 << 26;
constexpr int32_t Weighed(int16_t opinion, int16_t weight) {
  return int32_t{opinion} * weight;
}

// How many opinions of a bit may be other than 0.
inline constexpr size_t kMostOpinions = 25;
static_assert(int64_t{kMostOpinions} * kMostWeighed < INT32_MAX);

// What the weights make of the opinions, times 2 to the power of
// MixingWeights::kBits.
constexpr int32_t Mixed(const MixingOpinions &opinions,
                        const MixingWeights &weights) {
  int32_t sum = 0;
  // Only for speed.
#pragma clang loop vectorize_width(8)
  for (size_t i = 0; i < opinions.at.size(); ++i) {
    sum += Weighed(opinions.at[i], weights.at[i]);
  }
  return sum;
}

// Moves the weights towards the opinions that were right. `error` is how much
// more the bit was than its chance, of 65,536.
constexpr void LearnWeights(const MixingOpinions &opinions, int32_t error,
                            MixingWeights &weights) {
  auto force = static_cast<int16_t>((error * 7) >> 8);
  std::array<int16_t, 2 * kMixingLanes> moves;
  for (size_t i = 0; i < moves.size(); ++i) {
    int16_t twice = HighHalf(static_cast<int16_t>(opinions.at[i] * 16), force);
    // Half of it, rounded.
    moves[i] = static_cast<int16_t>((twice >> 1) + (twice & 1));
  }
  for (size_t i = 0; i < moves.size(); ++i) {
    weights.at[i] = static_cast<int16_t>(
        std::clamp(weights.at[i] + moves[i], -32'768, 32'767));
  }
}

// `chances` moved towards the bit's, each by its rate.
constexpr void LearnChances(bool bit, const MixingLanes<uint16_t> &rates,
                            MixingLanes<uint16_t> &chances) {
  // Turned over if the bit is 1, it is what is left to go.
  auto turn = static_cast<uint16_t>(bit ? 0xFFFF : 0);
  for (size_t i = 0; i < kMixingLanes; ++i) {
    auto left = static_cast<uint16_t>(chances.at[i] ^ turn);
    left = static_cast<uint16_t>(left - HighHalf(left, rates.at[i]));
    chances.at[i] = static_cast<uint16_t>(left ^ turn);
  }
}

}  // namespace refold

#endif  // REFOLD_MIXING_STEP_H_
