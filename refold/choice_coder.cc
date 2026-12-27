// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/choice_coder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace refold {
namespace {

// Chances are of 65,536. A logit is the logarithm of how much likelier a 1 is
// than a 0, times 256, and between -2048 and 2047.
constexpr int kLogits = 4096;
constexpr int kMostLogit = kLogits / 2 - 1;
constexpr uint32_t kFirstWeight = 19'661;
constexpr int kWeightBits = 16;
constexpr uint16_t kMostCount = 120;
constexpr uint16_t kSureCount = 30;

// 65,536 / (1 + e^-x) for x from -8 to 8 in steps of a half.
constexpr std::array<uint16_t, 33> kSigmoid = {
    22,    36,    60,    98,    162,   267,   439,   720,   1179,
    1921,  3108,  4971,  7812,  11955, 17625, 24743, 32768, 40793,
    47911, 53581, 57724, 60565, 62428, 63615, 64357, 64816, 65097,
    65269, 65374, 65438, 65476, 65500, 65514};

constexpr uint16_t ComputeChance(int logit) {
  int place = logit + kLogits / 2;
  auto step = static_cast<size_t>(place >> 7);
  int rest = place & 127;
  return static_cast<uint16_t>(
      (kSigmoid[step] * (128 - rest) + kSigmoid[step + 1] * rest) >> 7);
}

struct Tables {
  std::array<uint16_t, kLogits> chances = {};
  // Of the chance's highest 12 bits.
  std::array<int16_t, kLogits> logits = {};
  // 65,536 / (n + 1.6), by how often a context was seen.
  std::array<uint16_t, kMostCount + 1> rates = {};
};

constexpr Tables MakeTables() {
  Tables tables;
  for (int i = 0; i < kLogits; ++i) {
    tables.chances[static_cast<size_t>(i)] = ComputeChance(i - kLogits / 2);
  }
  // The first logit whose chance is as large.
  int logit = 0;
  for (size_t i = 0; i < kLogits; ++i) {
    while (logit < kLogits - 1 &&
           tables.chances[static_cast<size_t>(logit)] < i * 16 + 8) {
      ++logit;
    }
    tables.logits[i] = static_cast<int16_t>(logit - kLogits / 2);
  }
  for (uint32_t i = 0; i <= kMostCount; ++i) {
    tables.rates[i] = static_cast<uint16_t>(655'360 / (10 * i + 16));
  }
  return tables;
}

constexpr Tables kTables = MakeTables();

uint32_t HashOf(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t hash = context * 0x9E37'79B1U ^ (kind * 8 + place) * 0x85EB'CA6BU;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

}  // namespace

ChoiceCoder::ChoiceCoder(uint32_t table_bits)
    : reads_(false),
      table_bits_(table_bits),
      table_(size_t{1} << table_bits),
      weights_(kKinds) {
  for (Weights &weights : weights_) weights.fill(kFirstWeight);
}

ChoiceCoder::ChoiceCoder(uint32_t table_bits, std::span<const uint8_t> bytes)
    : ChoiceCoder(table_bits) {
  reads_ = true;
  in_ = bytes;
  for (int i = 0; i < 4; ++i) number_ = number_ << 8 | Next();
}

uint8_t ChoiceCoder::Next() {
  if (in_.empty()) return 0;
  uint8_t byte = in_.front();
  in_ = in_.subspan(1);
  return byte;
}

bool ChoiceCoder::Code(bool bit, uint16_t chance) {
  uint32_t split = range_.Split(range_.Part(chance));
  if (reads_) bit = number_ <= split;
  range_.Take(bit, split);
  while (range_.HasByte()) {
    if (reads_) {
      number_ = number_ << 8 | Next();
    } else {
      out_.push_back(static_cast<uint8_t>(range_.high >> 24));
    }
    range_.Shift();
  }
  return bit;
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
        count == 0 ? 0 : kTables.logits[static_cast<size_t>(chance)];
    opinions[2 * i + 1] = (chance - kLogits / 2) * count / (4 * kSureCount);
    sum += int64_t{weights[2 * i]} * opinions[2 * i] +
           int64_t{weights[2 * i + 1]} * opinions[2 * i + 1];
  }
  int logit = static_cast<int>(
      std::clamp<int64_t>(sum >> kWeightBits, -kMostLogit - 1, kMostLogit));
  uint16_t chance = kTables.chances[static_cast<size_t>(logit + kLogits / 2)];
  bit = Code(bit, chance);

  int32_t error = (bit ? 65'535 : 0) - chance;
  for (size_t i = 0; i < contexts.size(); ++i) {
    for (size_t j = 2 * i; j < 2 * i + 2; ++j) {
      weights[j] = std::clamp(weights[j] + (opinions[j] * (error >> 3) >> 10),
                              -(1 << 20), 1 << 20);
    }
    Counter &counter = *counters[i];
    int32_t missing = (bit ? 65'535 : 0) - counter.chance;
    counter.chance = static_cast<uint16_t>(
        counter.chance +
        static_cast<int32_t>(int64_t{missing} * kTables.rates[counter.count] /
                             65'536));
    if (counter.count < kMostCount) ++counter.count;
  }
  return bit;
}

uint32_t ChoiceCoder::Bits(uint32_t value, uint32_t count) {
  uint32_t result = 0;
  for (; count > 0; --count) {
    bool bit = Code((value >> (count - 1) & 1) != 0, 1U << 15);
    result = result << 1 | (bit ? 1U : 0U);
  }
  return result;
}

uint32_t ChoiceCoder::Number(uint32_t value, uint32_t kind, uint32_t context) {
  // One more than it, so that it has a highest bit, is written as how many bits
  // are below that, and those.
  uint64_t more = uint64_t{value} + 1;
  uint32_t bits = static_cast<uint32_t>(std::bit_width(more)) - 1;
  uint32_t count = 0;
  while (count < 32) {
    std::array<uint32_t, 2> contexts = {context * 40 + count, count};
    if (!Bit(count < bits, kind, contexts)) break;
    ++count;
  }
  uint64_t result = 1;
  for (uint32_t i = count; i > 0; --i) {
    bool bit = (more >> (i - 1) & 1) != 0;
    if (count - i < 2) {
      std::array<uint32_t, 1> contexts = {
          count * 8 + static_cast<uint32_t>(result & 3) + 4 * (count - i)};
      bit = Bit(bit, kind + 1, contexts);
    } else {
      bit = Bits(bit ? 1 : 0, 1) != 0;
    }
    result = result << 1 | (bit ? 1U : 0U);
  }
  return static_cast<uint32_t>(result - 1);
}

std::vector<uint8_t> ChoiceCoder::Finish() {
  uint8_t last = range_.LastByte();
  if (last != 0) out_.push_back(last);
  return std::exchange(out_, {});
}

}  // namespace refold
