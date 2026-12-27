// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/choice_coder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/choice_number.h"
#include "refold/logits.h"

namespace refold {
namespace {

constexpr uint32_t kFirstWeight = 19'661;
constexpr int kWeightBits = 16;
constexpr uint16_t kMostCount = 120;
constexpr uint16_t kSureCount = 30;

// 65,536 / (n + 1.6), by how often a context was seen.
constexpr std::array<uint16_t, kMostCount + 1> MakeRates() {
  std::array<uint16_t, kMostCount + 1> rates;
  for (uint32_t i = 0; i <= kMostCount; ++i) {
    rates[i] = static_cast<uint16_t>(655'360 / (10 * i + 16));
  }
  return rates;
}

constexpr std::array<uint16_t, kMostCount + 1> kRates = MakeRates();

uint32_t HashOf(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t hash = context * 0x9E37'79B1U ^ (kind * 8 + place) * 0x85EB'CA6BU;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

}  // namespace

ChoiceCoder::ChoiceCoder(uint32_t table_bits)
    : table_bits_(table_bits),
      table_(size_t{1} << table_bits),
      weights_(kKinds) {
  for (Weights &weights : weights_) weights.fill(kFirstWeight);
}

ChoiceCoder::ChoiceCoder(uint32_t table_bits, std::span<const uint8_t> bytes)
    : ChoiceCoder(table_bits) {
  coder_ = BitCoder(bytes);
}

bool ChoiceCoder::Bit(bool bit, uint32_t kind,
                      std::span<const uint32_t> contexts) {
  contexts = contexts.first(std::min(contexts.size(), kMostContexts));
  Weights &weights = weights_[kind % kKinds];
  std::array<Counter *, kMostContexts> counters;
  std::array<int32_t, 2 * kMostContexts> opinions;
  int64_t sum = 0;
  for (size_t i = 0; i < contexts.size(); ++i) {
    uint32_t hash = HashOf(kind, static_cast<uint32_t>(i), contexts[i]);
    counters[i] = &table_[hash >> (32 - table_bits_)];
    int chance = counters[i]->chance >> 4;
    int count = std::min(counters[i]->count, kSureCount);
    // What it was before, and the same with less said by the rare extremes and
    // by contexts that were seldom seen.
    opinions[2 * i] =
        count == 0 ? 0 : kLogitTables.logits[static_cast<size_t>(chance)];
    opinions[2 * i + 1] = (chance - kLogits / 2) * count / (4 * kSureCount);
    sum += int64_t{weights[2 * i]} * opinions[2 * i] +
           int64_t{weights[2 * i + 1]} * opinions[2 * i + 1];
  }
  uint16_t chance = kLogitTables.ChanceOf(sum >> kWeightBits);
  bit = coder_.Code(bit, chance);

  int32_t error = (bit ? 65'535 : 0) - chance;
  for (size_t i = 0; i < contexts.size(); ++i) {
    for (size_t j = 2 * i; j < 2 * i + 2; ++j) {
      weights[j] = std::clamp(weights[j] + (opinions[j] * (error >> 3) >> 10),
                              -(1 << 20), 1 << 20);
    }
    Counter &counter = *counters[i];
    int32_t missing = (bit ? 65'535 : 0) - counter.chance;
    counter.chance = static_cast<uint16_t>(
        counter.chance + static_cast<int32_t>(int64_t{missing} *
                                              kRates[counter.count] / 65'536));
    if (counter.count < kMostCount) ++counter.count;
  }
  return bit;
}

bool ChoiceCoder::PlainBit(bool bit) { return coder_.Code(bit, 1U << 15); }

uint32_t ChoiceCoder::Bits(uint32_t value, uint32_t count) {
  return CodeBits(*this, value, count);
}

uint32_t ChoiceCoder::Number(uint32_t value, uint32_t kind, uint32_t context) {
  return CodeNumber(*this, value, kind, context);
}

std::vector<uint8_t> ChoiceCoder::Finish() { return coder_.Finish(); }

}  // namespace refold
