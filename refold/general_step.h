// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of GeneralModel (refold/general_model.h), bit by bit: what is
// kept of a context, what that says of the next bit, how such opinions are
// weighed, and what is learned from the bit. It is apart from the model so that
// it can be proven (refold/core/proof/general_*_proof.cc).
//
// Everything is done in integers that cannot overflow, so it is the same on
// every machine, whatever the compiler makes of it.
//
// Chances are of 65,536. A logit is the logarithm of how much likelier a 1 is
// than a 0, times 256.
//
// Stored data depends on every number in here.
#ifndef REFOLD_GENERAL_STEP_H_
#define REFOLD_GENERAL_STEP_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace refold {

inline constexpr int32_t kMostLogit = 3071;

struct GeneralTables {
  // Of the logits from -kMostLogit - 1 to kMostLogit.
  std::array<uint16_t, 2 * (kMostLogit + 1)> chances = {};
  // Of the chance's highest 14 bits.
  std::array<int16_t, 1 << 14> logits = {};
  // By how many bits were seen, 4,096 / (n + 1.6).
  std::array<uint16_t, 1024> rates = {};
};

constexpr GeneralTables MakeGeneralTables() {
  GeneralTables tables;
  constexpr size_t kMiddle = kMostLogit + 1;
  constexpr uint64_t kOne = uint64_t{1} << 40;
  // e^(-1/256), of 2^24.
  constexpr uint64_t kStep = 16'711'808;
  // e^(-i/256).
  uint64_t power = kOne;
  for (size_t i = 0; i < kMiddle; ++i) {
    uint64_t chance = ((kOne << 16) + (kOne + power) / 2) / (kOne + power);
    chance = std::min<uint64_t>(chance, 65'535);
    tables.chances[kMiddle + i] = static_cast<uint16_t>(chance);
    tables.chances[kMiddle - i] = static_cast<uint16_t>(65'536 - chance);
    power = (power * kStep) >> 24;
  }
  tables.chances[0] = tables.chances[1];
  // The first logit whose chance is as large.
  size_t logit = 1;
  for (size_t i = 0; i < tables.logits.size(); ++i) {
    while (logit < tables.chances.size() - 1 &&
           tables.chances[logit] < i * 4 + 2) {
      ++logit;
    }
    tables.logits[i] = static_cast<int16_t>(static_cast<int32_t>(logit) -
                                            static_cast<int32_t>(kMiddle));
  }
  for (size_t n = 0; n < tables.rates.size(); ++n) {
    tables.rates[n] = static_cast<uint16_t>(40'960 / (10 * n + 16));
  }
  return tables;
}

inline constexpr GeneralTables kGeneralTables = MakeGeneralTables();

constexpr int32_t ClampedLogit(int32_t logit) {
  return std::clamp(logit, -kMostLogit, kMostLogit);
}
constexpr uint16_t ChanceOfLogit(int32_t logit) {
  int32_t place = ClampedLogit(logit) + kMostLogit + 1;
  return kGeneralTables.chances[static_cast<size_t>(place)];
}
constexpr int32_t LogitOfChance(uint16_t chance) {
  return kGeneralTables.logits[chance >> 2];
}

// What was seen of one bit in one context: how likely a 1 is, how often it was
// asked, and the last bits, behind a 1 that says where they begin.
struct SeenBits {
  static constexpr uint8_t kMostCount = 255;

  uint16_t chance = 1U << 15;
  uint8_t count = 0;
  uint8_t last = 1;

  // `rate` is that of `count`.
  constexpr void Learn(bool bit, uint16_t rate) {
    // It moves by a part of the way that is left, so never past the end.
    uint32_t way = bit ? 65'535U - chance : chance;
    uint32_t step = way * rate >> 12;
    chance = static_cast<uint16_t>(bit ? chance + step : chance - step);
    if (count < kMostCount) ++count;
    // Once there are 7 bits, the 1 stays before them.
    uint32_t longer = uint32_t{last} << 1 | (bit ? 1U : 0U);
    last = static_cast<uint8_t>(last >= 128 ? 128 | (longer & 127) : longer);
  }
};
static_assert(sizeof(SeenBits) == 4);

// Bits that look alike by that are said to be of one of these kinds, and what
// is learned is how likely a 1 is after each kind.
inline constexpr size_t kSeenKinds = size_t{64} * 8 * 8;
// `logit` is that of the chance. There has to be a count.
constexpr size_t KindOfSeen(const SeenBits &seen, int32_t logit) {
  auto part = static_cast<size_t>(std::clamp((logit + 1536) / 48, 0, 63));
  size_t n = seen.count;
  size_t often = n < 4     ? n - 1
                 : n < 8   ? 3
                 : n < 16  ? 4
                 : n < 64  ? 5
                 : n < 200 ? 6
                           : 7;
  return (part * 8 + (often & 7)) * 8 + (seen.last & 7U);
}
// The chance that a kind begins with: that of its part.
constexpr uint16_t FirstChanceOfKind(size_t kind) {
  return static_cast<uint16_t>(
      ChanceOfLogit(static_cast<int32_t>(kind >> 6 & 63) * 48 - 1536 + 24));
}

// A chance of 22 bits, and how many bits it was learned from, in 10.
class LearnedChance {
 public:
  constexpr LearnedChance() = default;
  constexpr explicit LearnedChance(uint16_t chance)
      : bits_(uint32_t{chance} << 16) {}

  constexpr uint16_t chance() const {
    return static_cast<uint16_t>(bits_ >> 16);
  }
  constexpr uint32_t count() const { return bits_ & 1023; }

  // `rate` is that of the count, and `most` the count at which it stays.
  constexpr void Learn(bool bit, uint16_t rate, uint32_t most) {
    uint32_t before = bits_ >> 10;
    uint32_t way = bit ? (1U << 22) - 1 - before : before;
    auto step = static_cast<uint32_t>(uint64_t{way} * rate >> 12);
    uint32_t after = bit ? before + step : before - step;
    uint32_t seen = count();
    bits_ = after << 10 | (seen < most ? seen + 1 : seen);
  }

 private:
  uint32_t bits_ = 1U << 31;
};
static_assert(sizeof(LearnedChance) == 4);

// How much an opinion counts, times 2^20: 8 at most, up or down.
inline constexpr int32_t kWeightOne = 1 << 20;
inline constexpr int32_t kMostWeight = 8 * kWeightOne - 1;

// An opinion, which is a logit, by its weight, times 2^6.
constexpr int32_t WeighedLogit(int32_t logit, int32_t weight) {
  return (logit * (weight >> 4)) >> 10;
}
// The most that is, up or down, and so how many of them may be added.
inline constexpr int32_t kMostWeighedLogit = 1'572'353;
inline constexpr size_t kMostOpinionsOfBit = 512;
static_assert(int64_t{kMostWeighedLogit} * int64_t{kMostOpinionsOfBit} <
              INT32_MAX);

// How fast weights learn, of 65,536. It is `slow` in the long run, and five
// times that for weights that were not used yet.
constexpr int32_t WeightRate(int32_t slow, uint32_t used) {
  return slow + slow * 1024 / static_cast<int32_t>(256 + used);
}
inline constexpr int32_t kMostSlowRate = 512;
// From there on it does not change.
inline constexpr uint32_t kMostUsed = 1U << 20;

// What weights learn from: how much more the bit was than its chance.
constexpr int32_t WeightForce(bool bit, uint16_t chance, int32_t rate) {
  return ((bit ? 65'536 : 0) - int32_t{chance}) * rate >> 8;
}
constexpr int32_t LearnedWeight(int32_t weight, int32_t logit, int32_t force) {
  return std::clamp(weight + ((logit * force + 2048) >> 12), -kMostWeight - 1,
                    kMostWeight);
}

}  // namespace refold

#endif  // REFOLD_GENERAL_STEP_H_
