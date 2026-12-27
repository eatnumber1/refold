// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mixing_coder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/choice_number.h"
#include "refold/logits.h"
#include "refold/mixing_step.h"

namespace refold {
namespace {

// 16 MiB of counters. Half as many would cost 0.02% of a video.
constexpr uint32_t kTableBits = 22;
constexpr uint32_t kRowBits = 4;
static_assert(MixingCoder::kRow == 1U << kRowBits);
constexpr int16_t kFirstWeight = 1375;
constexpr uint32_t kWeightsOfContextsBits = 12;
// The opinion that never changes, and its place, which no context has.
constexpr int16_t kConstant = 77;
static_assert(MixingCoder::kMostContexts < kMixingLanes);
// Two of each context, and the one that never changes.
static_assert(2 * MixingCoder::kMostContexts + 1 == kMostOpinions);
constexpr size_t kConstantAt = MixingCoder::kMostContexts;
// How far a bit moves a correction: one part in so many.
constexpr int32_t kCorrectionRate = 100;

// Times 16, so that its product with a part of 4,096 is the logit's.
int16_t LogitOf(uint16_t chance) {
  return static_cast<int16_t>(kLogitTables.LogitOf(chance) * 16);
}

uint32_t HashOf(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t hash =
      (context + place * 0x85EB'CA6BU) * 0x9E37'79B1U ^ kind * 0xC2B2'AE35U;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

}  // namespace

MixingCoder::MixingCoder()
    : table_(size_t{1} << kTableBits),
      weights_of_kinds_(kKinds),
      weights_of_sets_(size_t{kKinds} * kSets),
      weights_of_contexts_(size_t{1} << kWeightsOfContextsBits),
      corrections_(kKinds) {
  for (std::vector<MixingWeights> *all :
       {&weights_of_kinds_, &weights_of_sets_, &weights_of_contexts_}) {
    for (MixingWeights &weights : *all) weights.at.fill(kFirstWeight);
  }
  for (Correction &correction : corrections_) {
    for (size_t i = 0; i < kSteps; ++i) {
      correction[i] =
          kLogitTables.ChanceOf(static_cast<int64_t>(i) * 128 - kLogits / 2);
    }
  }
}

MixingCoder::MixingCoder(std::span<const uint8_t> bytes) : MixingCoder() {
  coder_ = BitCoder(bytes);
}

uint32_t MixingCoder::Row(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t row = HashOf(kind % kKinds, place, context) >>
                 (32 - kTableBits + kRowBits) << kRowBits;
  __builtin_prefetch(&table_[row], 1);
  return row;
}

MixingCoder::Guess MixingCoder::Foresee(uint32_t kind, uint32_t set,
                                        std::span<const uint32_t> cells) {
  Guess guess;
  guess.count = std::min(cells.size(), kMostContexts);
  MixingLanes<int16_t> slow_logits;
  MixingLanes<int16_t> fast_logits;
  MixingLanes<int16_t> slow_parts;
  MixingLanes<int16_t> fast_parts;
  for (size_t i = 0; i < guess.count; ++i) {
    MixingCounter &counter = table_[cells[i] % (1U << kTableBits)];
    guess.cells[i] = &counter;
    uint32_t count = counter.count();
    guess.counters.slow.at[i] = counter.slow();
    guess.counters.fast.at[i] = counter.fast();
    guess.counters.slow_rate.at[i] = kMixingRates.slow[count];
    guess.counters.fast_rate.at[i] = kMixingRates.fast[count];
    slow_logits.at[i] = LogitOf(counter.slow());
    fast_logits.at[i] = LogitOf(counter.fast());
    slow_parts.at[i] = kMixingRates.slow_part[count];
    fast_parts.at[i] = kMixingRates.fast_part[count];
  }
  for (size_t i = 0; i < kMixingLanes; ++i) {
    guess.opinions.at[i] = Opinion(slow_logits.at[i], slow_parts.at[i]);
  }
  for (size_t i = 0; i < kMixingLanes; ++i) {
    guess.opinions.at[kMixingLanes + i] =
        Opinion(fast_logits.at[i], fast_parts.at[i]);
  }
  guess.opinions.at[kConstantAt] = kConstant;

  kind %= kKinds;
  uint32_t first = cells.empty() ? 0 : cells[0] * 0x9E37'79B1U;
  guess.weights = {
      &weights_of_kinds_[kind],
      &weights_of_sets_[size_t{kind} * kSets + set % kSets],
      &weights_of_contexts_[first >> (32 - kWeightsOfContextsBits)]};
  int64_t sum = 0;
  for (size_t i = 0; i < guess.weights.size(); ++i) {
    int32_t logit = Mixed(guess.opinions, *guess.weights[i]);
    guess.chances[i] = kLogitTables.ChanceOf(logit >> MixingWeights::kBits);
    sum += logit;
  }
  int64_t mixed = std::clamp<int64_t>(sum / (3 << MixingWeights::kBits),
                                      -kLogits / 2, kLogits / 2 - 1);

  auto place = static_cast<size_t>(mixed + kLogits / 2);
  Correction &correction = corrections_[kind];
  guess.around = {&correction[place >> 7], &correction[(place >> 7) + 1]};
  guess.rest = static_cast<int32_t>(place & 127);
  int32_t corrected =
      (*guess.around[0] * (128 - guess.rest) + *guess.around[1] * guess.rest) >>
      7;
  guess.chance =
      static_cast<uint16_t>((kLogitTables.ChanceOf(mixed) * 2 + corrected) / 3);
  return guess;
}

void MixingCoder::Learn(Guess &guess, bool bit) {
  int32_t target = bit ? 65'535 : 0;
  std::array<int32_t, 2> shares = {128 - guess.rest, guess.rest};
  for (size_t i = 0; i < shares.size(); ++i) {
    uint16_t &step = *guess.around[i];
    step = static_cast<uint16_t>(step + (target - step) * shares[i] /
                                            (128 * kCorrectionRate));
  }
  for (size_t i = 0; i < guess.weights.size(); ++i) {
    LearnWeights(guess.opinions, target - guess.chances[i], *guess.weights[i]);
  }
  MixingCounters &counters = guess.counters;
  LearnChances(bit, counters.slow_rate, counters.slow);
  LearnChances(bit, counters.fast_rate, counters.fast);
  for (size_t i = 0; i < guess.count; ++i) {
    MixingCounter &counter = *guess.cells[i];
    counter = MixingCounter(counters.slow.at[i], counters.fast.at[i],
                            counter.count() + 1);
  }
}

bool MixingCoder::BitAt(bool bit, uint32_t kind, uint32_t set,
                        std::span<const uint32_t> cells) {
  Guess guess = Foresee(kind, set, cells);
  // From here on `bit` is what the reader has too.
  bit = coder_.Code(bit, guess.chance);
  Learn(guess, bit);
  return bit;
}

bool MixingCoder::Bit(bool bit, uint32_t kind, uint32_t set,
                      std::span<const uint32_t> contexts) {
  std::array<uint32_t, kMostContexts> cells;
  size_t count = std::min(contexts.size(), kMostContexts);
  for (size_t i = 0; i < count; ++i) {
    cells[i] = HashOf(kind % kKinds, static_cast<uint32_t>(i), contexts[i]) >>
               (32 - kTableBits);
  }
  return BitAt(bit, kind, set, std::span(cells).first(count));
}

uint32_t MixingCoder::Bits(uint32_t value, uint32_t count) {
  return CodeBits(*this, value, count);
}

}  // namespace refold
