// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mixing_coder_1.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/choice_number.h"
#include "refold/logits.h"

namespace refold::version_1 {
namespace {

constexpr uint32_t kTableBits = 22;
constexpr int32_t kFirstWeight = 5500;
constexpr int32_t kMostWeight = 1 << 20;
constexpr uint32_t kWeightBits = 16;
constexpr uint32_t kWeightsOfContextsBits = 12;
// The opinion that never changes.
constexpr int32_t kConstant = 77;
constexpr uint16_t kMostCount = 1000;
// From then on a context says all that it has to say.
constexpr uint16_t kSureCount = 8;
// The least that a bit moves the fast one of a counter's chances.
constexpr int32_t kLeastFastRate = 7000;
// How far a bit moves a correction: one part in so many.
constexpr int32_t kCorrectionRate = 100;

struct Rates {
  // 65,536 / (n + 1.6) and 65,536 / (n + 2), by how often a context was seen.
  std::array<int32_t, kMostCount + 1> slow = {};
  std::array<int32_t, kMostCount + 1> fast = {};
};

constexpr Rates MakeRates() {
  Rates rates;
  for (int32_t i = 0; i <= kMostCount; ++i) {
    auto place = static_cast<size_t>(i);
    rates.slow[place] = 655'360 / (10 * i + 16);
    rates.fast[place] = std::max(kLeastFastRate, 65'536 / (i + 2));
  }
  return rates;
}

constexpr Rates kRates = MakeRates();

uint32_t HashOf(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t hash =
      (context + place * 0x85EB'CA6BU) * 0x9E37'79B1U ^ kind * 0xC2B2'AE35U;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

// `chance` moved by `rate` of 65,536 towards the bit's.
uint16_t Moved(uint16_t chance, int32_t target, int32_t rate) {
  return static_cast<uint16_t>(chance +
                               int64_t{target - chance} * rate / 65'536);
}

}  // namespace

MixingCoder::MixingCoder()
    : table_(size_t{1} << kTableBits),
      weights_of_kinds_(kKinds),
      weights_of_sets_(size_t{kKinds} * kSets),
      weights_of_contexts_(size_t{1} << kWeightsOfContextsBits),
      corrections_(kKinds) {
  for (std::vector<Weights> *all :
       {&weights_of_kinds_, &weights_of_sets_, &weights_of_contexts_}) {
    for (Weights &weights : *all) weights.fill(kFirstWeight);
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

MixingCoder::Guess MixingCoder::Foresee(uint32_t kind, uint32_t set,
                                        std::span<const uint32_t> contexts) {
  contexts = contexts.first(std::min(contexts.size(), kMostContexts));
  kind %= kKinds;
  Guess guess;
  guess.contexts = contexts.size();
  size_t count = 0;
  for (size_t i = 0; i < contexts.size(); ++i) {
    uint32_t hash = HashOf(kind, static_cast<uint32_t>(i), contexts[i]);
    Counter *counter = &table_[hash >> (32 - kTableBits)];
    guess.counters[i] = counter;
    // Of 256: less is said by contexts that were seldom seen.
    int32_t sure = std::min(counter->count, kSureCount) * 256 / kSureCount;
    guess.opinions[count++] =
        kLogitTables.LogitOf(counter->slow) * (64 + 3 * sure / 4) >> 8;
    guess.opinions[count++] = kLogitTables.LogitOf(counter->fast) * sure >> 8;
  }
  guess.opinions[count++] = kConstant;

  uint32_t first =
      HashOf(kind, kMostContexts, contexts.empty() ? 0 : contexts[0]);
  guess.weights = {
      &weights_of_kinds_[kind],
      &weights_of_sets_[size_t{kind} * kSets + set % kSets],
      &weights_of_contexts_[first >> (32 - kWeightsOfContextsBits)]};
  int64_t sum = 0;
  for (size_t i = 0; i < guess.weights.size(); ++i) {
    int64_t logit = 0;
    for (size_t j = 0; j < count; ++j) {
      logit += int64_t{guess.opinions[j]} * (*guess.weights[i])[j];
    }
    guess.chances[i] = kLogitTables.ChanceOf(logit >> kWeightBits);
    sum += logit;
  }
  int64_t mixed = std::clamp<int64_t>(sum / (3 << kWeightBits), -kLogits / 2,
                                      kLogits / 2 - 1);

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

void MixingCoder::Learn(const Guess &guess, bool bit) {
  int32_t target = bit ? 65'535 : 0;
  std::array<int32_t, 2> shares = {128 - guess.rest, guess.rest};
  for (size_t i = 0; i < shares.size(); ++i) {
    uint16_t &step = *guess.around[i];
    step = static_cast<uint16_t>(step + (target - step) * shares[i] /
                                            (128 * kCorrectionRate));
  }
  for (size_t i = 0; i < guess.weights.size(); ++i) {
    int32_t error = target - guess.chances[i];
    for (size_t j = 0; j < 2 * guess.contexts + 1; ++j) {
      int32_t &weight = (*guess.weights[i])[j];
      int64_t move = (int64_t{error} * guess.opinions[j] * 7 + (1 << 18)) >> 19;
      weight = static_cast<int32_t>(
          std::clamp<int64_t>(weight + move, -kMostWeight, kMostWeight));
    }
  }
  for (size_t i = 0; i < guess.contexts; ++i) {
    Counter &counter = *guess.counters[i];
    counter.slow = Moved(counter.slow, target, kRates.slow[counter.count]);
    counter.fast = Moved(counter.fast, target, kRates.fast[counter.count]);
    if (counter.count < kMostCount) ++counter.count;
  }
}

bool MixingCoder::Bit(bool bit, uint32_t kind, uint32_t set,
                      std::span<const uint32_t> contexts) {
  Guess guess = Foresee(kind, set, contexts);
  // From here on `bit` is what the reader has too.
  bit = coder_.Code(bit, guess.chance);
  Learn(guess, bit);
  return bit;
}

uint32_t MixingCoder::Bits(uint32_t value, uint32_t count) {
  return CodeBits(*this, value, count);
}

}  // namespace refold::version_1
