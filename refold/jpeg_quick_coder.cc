// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_quick_coder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/logits.h"

namespace refold {
namespace {

// Vectors, and not loops over arrays, as a processor waits where it reads eight
// numbers at once that were just written one by one.
using Signed = int16_t __attribute__((vector_size(16)));
using Unsigned = uint16_t __attribute__((vector_size(16)));
using WideSigned = int32_t __attribute__((vector_size(32)));
using WideUnsigned = uint32_t __attribute__((vector_size(32)));
using HalfWide = int32_t __attribute__((vector_size(16)));

// The upper halves of the products.
Signed HighHalf(Signed a, Signed b) {
  return __builtin_convertvector((__builtin_convertvector(a, WideSigned) *
                                  __builtin_convertvector(b, WideSigned)) >>
                                     16,
                                 Signed);
}
Unsigned HighHalf(Unsigned a, Unsigned b) {
  return __builtin_convertvector((__builtin_convertvector(a, WideUnsigned) *
                                  __builtin_convertvector(b, WideUnsigned)) >>
                                     16,
                                 Unsigned);
}

// The sum of the products. It fits: each opinion is less than 2^12.
int32_t SumOfProducts(Signed opinions, Signed weights) {
  WideSigned products = __builtin_convertvector(opinions, WideSigned) *
                        __builtin_convertvector(weights, WideSigned);
  HalfWide sums = __builtin_shufflevector(products, products, 0, 2, 4, 6) +
                  __builtin_shufflevector(products, products, 1, 3, 5, 7);
  sums += __builtin_shufflevector(sums, sums, 2, 3, 0, 1);
  return sums[0] + sums[1];
}

// Weights are of 16,384.
constexpr int kWeightBits = 14;
constexpr int16_t kFirstWeight = 5'734;
// The opinion that never changes.
constexpr int16_t kConstant = 64;
// A cell goes at least a sixtieth of the way to a bit.
constexpr int16_t kLeastRate = 1'092;
// How far a bit moves a correction and the chance of a digit: 1 / 2^this.
constexpr int kSlowRateBits = 6;
// No bit is surer than this, of 65,536.
constexpr int32_t kLeastChance = 24;

int32_t Clamped(int32_t logit) {
  return std::clamp(logit, -kLogits / 2, kLogits / 2 - 1);
}

uint16_t Moved(uint16_t chance, bool bit) {
  int32_t target = bit ? 65'535 : 0;
  return static_cast<uint16_t>(chance + ((target - chance) >> kSlowRateBits));
}

uint16_t Usable(int32_t chance) {
  return static_cast<uint16_t>(
      std::clamp(chance, kLeastChance, 65'536 - kLeastChance));
}

uint32_t HashOf(uint32_t context, uint32_t place) {
  uint32_t hash = (context + place * 0x85EB'CA6BU) * 0x9E37'79B1U;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

}  // namespace

JpegQuickCoder::JpegQuickCoder(uint32_t table_bits)
    : table_bits_(std::clamp(table_bits, kFewestTableBits, kMostTableBits)),
      table_(size_t{kNodes} << table_bits_),
      digits_(kDigits, 0x8000) {
  Weights first;
  first.fill(kFirstWeight);
  for (std::vector<Weights> &weights : weights_) {
    weights.assign(size_t{kSets} * kNodes, first);
  }
  Correction correction;
  for (size_t i = 0; i < kSteps; ++i) {
    correction[i] =
        kLogitTables.ChanceOf(static_cast<int64_t>(i) * 128 - kLogits / 2);
  }
  corrections_.assign(size_t{kCorrections} * kNodes, correction);
}

JpegQuickCoder::JpegQuickCoder(uint32_t table_bits,
                               std::span<const uint8_t> bytes)
    : JpegQuickCoder(table_bits) {
  coder_ = BitCoder(bytes);
}

JpegQuickCoder::Rows JpegQuickCoder::RowsOf(const Contexts &contexts) const {
  Rows rows;
  for (uint32_t i = 0; i < kContexts; ++i) {
    rows.starts[i] =
        (HashOf(contexts[i], i + 1) >> (32 - table_bits_)) * kNodes;
    __builtin_prefetch(&table_[rows.starts[i]], 1);
  }
  return rows;
}

JpegQuickCoder::Rows JpegQuickCoder::PartOf(const Rows &rows,
                                            uint32_t part) const {
  uint32_t other = (part * 0x9E37'79B1U >> (32 - table_bits_)) * kNodes;
  Rows parts;
  for (size_t i = 0; i < kContexts; ++i) {
    parts.starts[i] = rows.starts[i] ^ other;
  }
  return parts;
}

bool JpegQuickCoder::Bit(bool bit, uint32_t node, const Rows &rows,
                         const Sets &sets) {
  node %= kNodes;
  std::array<Cell *, kContexts> cells;
  auto cell = [&](size_t i) {
    cells[i] = &table_[rows.starts[i] + node];
    return *cells[i];
  };
  std::array<Cell, kContexts> seen = {cell(0), cell(1), cell(2),
                                      cell(3), cell(4), cell(5)};
  auto logit = [&](size_t i) {
    return static_cast<int16_t>(kLogitTables.LogitOf(seen[i].chance));
  };
  Unsigned chances = {seen[0].chance, seen[1].chance, seen[2].chance,
                      seen[3].chance, seen[4].chance, seen[5].chance};
  Unsigned rates = {seen[0].rate, seen[1].rate, seen[2].rate,
                    seen[3].rate, seen[4].rate, seen[5].rate};
  Signed opinions = {logit(0), logit(1), logit(2), logit(3),
                     logit(4), logit(5), 0,        kConstant};
  // A cell that saw little says less. No rate is over 2^15.
  opinions -= HighHalf(opinions, std::bit_cast<Signed>(rates));

  std::array<Weights *, 2> weights;
  std::array<int32_t, 2> mixes;
  for (size_t i = 0; i < 2; ++i) {
    weights[i] = &weights_[i][size_t{sets.weights[i] % kSets} * kNodes + node];
    mixes[i] =
        Clamped(SumOfProducts(opinions, std::bit_cast<Signed>(*weights[i])) >>
                kWeightBits);
  }
  int32_t mixed = (mixes[0] + mixes[1]) >> 1;
  auto place = static_cast<uint32_t>(mixed + kLogits / 2);
  auto rest = static_cast<int32_t>(place % 128);
  Correction &correction =
      corrections_[size_t{sets.correction % kCorrections} * kNodes + node];
  uint32_t step = place / 128;
  int32_t corrected =
      (correction[step] * (128 - rest) + correction[step + 1] * rest) >> 7;
  bit =
      coder_.Code(bit, Usable((kLogitTables.ChanceOf(mixed) + corrected) >> 1));

  // From here on the reader knows the bit too.
  uint16_t &nearer = correction[step + (rest < 64 ? 0 : 1)];
  nearer = Moved(nearer, bit);
  for (size_t i = 0; i < 2; ++i) {
    int32_t error = (bit ? 65'535 : 0) - kLogitTables.ChanceOf(mixes[i]);
    Signed moves =
        HighHalf(opinions, Signed{} + static_cast<int16_t>(error >> 1));
    *weights[i] = std::bit_cast<Weights>(__builtin_elementwise_add_sat(
        std::bit_cast<Signed>(*weights[i]), moves));
  }
  // Turned over if the bit is 1, a chance is what is left to go.
  Unsigned turn = Unsigned{} + static_cast<uint16_t>(bit ? 0xFFFF : 0);
  chances ^= turn;
  chances -= HighHalf(chances, rates);
  chances ^= turn;
  // 1 / n becomes about 1 / (n + 1).
  rates -= HighHalf(rates, rates);
  rates = std::bit_cast<Unsigned>(__builtin_elementwise_max(
      std::bit_cast<Signed>(rates), Signed{} + kLeastRate));
  for (size_t i = 0; i < kContexts; ++i) {
    *cells[i] = {.chance = chances[i], .rate = rates[i]};
  }
  return bit;
}

bool JpegQuickCoder::Digit(bool bit, uint32_t context) {
  uint16_t &chance = digits_[context % kDigits];
  bit = coder_.Code(bit, Usable(chance));
  chance = Moved(chance, bit);
  return bit;
}

}  // namespace refold
