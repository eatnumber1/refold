// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_coder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/eight_floats.h"
#include "refold/exact_float.h"

namespace refold {
namespace {

constexpr int32_t kMostLearned = int32_t{1} << 21;
constexpr size_t kLogits = 4096;

// A cell counts to so many.
constexpr uint32_t kMostCount = 63;
// By how much of 65,536 a cell goes to the bit, by how often it was asked. What
// it was of late goes at least a twelfth of the way.
struct Rates {
  std::array<int32_t, kMostCount + 1> all = {};
  std::array<int32_t, kMostCount + 1> late = {};
};
constexpr Rates MakeRates() {
  Rates rates;
  for (size_t i = 0; i <= kMostCount; ++i) {
    rates.all[i] = 655'360 / (static_cast<int32_t>(i) * 10 + 16);
    rates.late[i] = std::max(rates.all[i], 65'536 / 12);
  }
  return rates;
}
constexpr Rates kRates = MakeRates();

// How sure a cell is, by how often it was asked.
constexpr uint32_t kSureCount = 7;

uint32_t HashOf(uint32_t context, uint32_t place) {
  uint32_t hash = (context + place * 0x85EB'CA6BU) * 0x9E37'79B1U;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

}  // namespace

template <class Float>
JpegCoder<Float>::JpegCoder(uint32_t table_bits)
    : table_bits_(std::clamp(table_bits, kFewestTableBits, kMostTableBits)),
      table_(size_t{kRow} << table_bits_),
      logits_(kLogits) {
  for (size_t i = 0; i < kLogits; ++i) {
    Float chance = (FromWhole<Float>(static_cast<int32_t>(i)) + Float(0.5F)) *
                   Float(1.0F / kLogits);
    logits_[i] = Logarithm(chance / (Float(1.0F) - chance));
  }

  // Of the opinions, the cells as they were all along and of late. The last
  // eight are the ninth cell twice, one that never changes, and zeros.
  Inputs first;
  constexpr std::array<Float, 3> kFirst = {Float(0.1F), Float(0.07F),
                                           Float(0.05F)};
  for (size_t i = 0; i < 3; ++i) {
    first[i] = EightFloats<Float>::All(kFirst[i]);
  }
  first[3][0] = kFirst[1];
  first[3][1] = kFirst[2];
  first[3][2] = kFirst[0];
  weights_[0].assign(1, first);
  weights_[1].assign(kNodes, first);
  for (size_t i = 2; i < kMixes; ++i) {
    weights_[i].assign(size_t{kSets} * kNodes, first);
  }
  EightFloats<Float> last;
  for (size_t i = 0; i < kMixes; ++i) last[i] = Float(1.0F / kMixes);
  last_weights_.assign(size_t{kKinds} * kNodes, last);

  Correction correction;
  for (size_t i = 0; i < kSteps; ++i) {
    correction[i] =
        Sigmoid(FromWhole<Float>(static_cast<int32_t>(i) - 16) * Float(0.5F));
  }
  corrections_[0].assign(size_t{kKinds} * kNodes, correction);
  corrections_[1].assign(size_t{kKinds} * kSets * kNodes, correction);
}

template <class Float>
JpegCoder<Float>::JpegCoder(uint32_t table_bits, std::span<const uint8_t> bytes)
    : JpegCoder(table_bits) {
  coder_ = BitCoder(bytes);
}

template <class Float>
typename JpegCoder<Float>::Rows JpegCoder<Float>::RowsOf(
    const Contexts &contexts, uint32_t part) const {
  Rows rows;
  for (uint32_t i = 0; i < kContexts; ++i) {
    rows.starts[i] =
        (HashOf(contexts[i], part * kContexts + i) >> (32 - table_bits_)) *
        kRow;
    __builtin_prefetch(&table_[rows.starts[i]], 1);
  }
  return rows;
}

template <class Float>
void JpegCoder<Float>::Foresee(uint32_t node, const Rows &rows,
                               const EightFloats<Float> &opinions,
                               const Sets &sets, Guess &guess) {
  Float one(1.0F);
  Float half(0.5F);
  std::array<Float, kContexts> all;
  std::array<Float, kContexts> late;
  for (size_t i = 0; i < kContexts; ++i) {
    Cell &cell = table_[rows.starts[i] + node % kRow];
    guess.cells[i] = &cell;
    // A cell is worth more once it was asked some times.
    uint32_t count = std::min(cell.late & kMostCount, kSureCount);
    Float sure = FromWhole<Float>(static_cast<int32_t>(count)) *
                 Float(1.0F / kSureCount);
    all[i] = logits_[cell.all >> 4] * (half + half * sure);
    late[i] =
        FromWhole<Float>((cell.late >> 6) - 512) * Float(3.0F / 1024) * sure;
  }
  Inputs &inputs = guess.inputs;
  inputs[0] = Clamped(opinions, Float(-8.0F), Float(8.0F));
  for (size_t i = 0; i < kEight; ++i) {
    inputs[1][i] = all[i];
    inputs[2][i] = late[i];
  }
  static_assert(kContexts == kEight + 1);
  inputs[3] = {};
  inputs[3][0] = all[kEight];
  inputs[3][1] = late[kEight];
  inputs[3][2] = Float(0.3F);

  auto set_of = [&](size_t i) { return sets.weights[i] % kSets * kNodes; };
  guess.weights = {
      weights_[0].data(), &weights_[1][node], &weights_[2][set_of(0) + node],
      &weights_[3][set_of(1) + node], &weights_[4][set_of(2) + node]};
  EightFloats<Float> logits;
  for (size_t i = 0; i < kMixes; ++i) {
    const Inputs &weights = *guess.weights[i];
    logits[i] = (((inputs[0] * weights[0] + inputs[1] * weights[1]) +
                  inputs[2] * weights[2]) +
                 inputs[3] * weights[3])
                    .Sum();
  }
  logits = Clamped(logits, Float(-11.0F), Float(11.0F));
  logits[kMixes] = Float(0.3F);
  uint32_t of_kind = sets.kind % kKinds;
  guess.last_weights = &last_weights_[of_kind * kNodes + node];
  Float mixed = Clamped((logits * *guess.last_weights).Sum(), Float(-10.0F),
                        Float(10.0F));
  logits[kEight - 1] = mixed;
  guess.logits = logits;
  EightFloats<Float> ones = EightFloats<Float>::All(one);
  guess.chances = ones / (Exponential(EightFloats<Float>() - logits) + ones);

  Float place =
      Clamped(mixed, Float(-7.99F), Float(7.99F)) * Float(2.0F) + Float(16.0F);
  // Below or at `place`.
  int32_t below = Nearest(place - half);
  guess.rest = place - FromWhole<Float>(below);
  std::array<Correction *, 2> corrections = {
      &corrections_[0][of_kind * kNodes + node],
      &corrections_[1][(of_kind * kSets + sets.correction % kSets) * kNodes +
                       node]};
  Float sum = guess.chances[kEight - 1] * Float(2.0F);
  for (size_t i = 0; i < 2; ++i) {
    auto step = static_cast<size_t>(below);
    guess.around[i] = {&(*corrections[i])[step], &(*corrections[i])[step + 1]};
    sum = sum + (*guess.around[i][0] * (one - guess.rest) +
                 *guess.around[i][1] * guess.rest);
  }
  guess.chance = sum * Float(0.25F);
}

template <class Float>
void JpegCoder<Float>::Learn(Guess &guess, bool bit) {
  Float one(1.0F);
  Float value(bit ? 1.0F : 0.0F);
  Float rate =
      Float(0.002F) +
      Float(0.02F) / (one + FromWhole<Float>(learned_) * Float(1.0F / 20'000));
  learned_ = std::min(learned_ + 1, kMostLearned);
  for (size_t i = 0; i < kMixes; ++i) {
    Float step = (value - guess.chances[i]) * rate;
    Inputs &weights = *guess.weights[i];
    for (size_t j = 0; j < kInputs; ++j) {
      weights[j] = weights[j] + guess.inputs[j] * step;
    }
  }
  Float step = (value - guess.chances[kEight - 1]) * Float(0.0005F);
  EightFloats<Float> logits = guess.logits;
  // The mix itself, which is none of what it is mixed from.
  logits[kEight - 1] = Float();
  *guess.last_weights = *guess.last_weights + logits * step;

  Float correction_rate(0.01F);
  for (std::array<Float *, 2> around : guess.around) {
    *around[0] = *around[0] +
                 (value - *around[0]) * (correction_rate * (one - guess.rest));
    *around[1] =
        *around[1] + (value - *around[1]) * (correction_rate * guess.rest);
  }

  for (Cell *cell : guess.cells) {
    uint32_t count = cell->late & kMostCount;
    int32_t all = cell->all;
    all += static_cast<int32_t>(int64_t{(bit ? 0xFFFF : 0) - all} *
                                kRates.all[count] / 65'536);
    int32_t late = cell->late >> 6;
    late += (((bit ? 1023 : 0) - late) * kRates.late[count] +
             (bit ? 32'768 : -32'768)) /
            65'536;
    cell->all = static_cast<uint16_t>(all);
    cell->late = static_cast<uint16_t>(static_cast<uint32_t>(late) << 6 |
                                       std::min(count + 1, kMostCount));
  }
}

template <class Float>
bool JpegCoder<Float>::Bit(bool bit, uint32_t node, const Rows &rows,
                           const EightFloats<Float> &opinions,
                           const Sets &sets) {
  node %= kNodes;
  Guess guess;
  Foresee(node, rows, opinions, sets, guess);
  Float chance =
      Clamped(guess.chance, Float(1.0F / 16'384), Float(1.0F - 1.0F / 16'384));
  bit = coder_.Code(bit,
                    static_cast<uint16_t>(Nearest(chance * Float(65'536.0F))));
  Learn(guess, bit);
  return bit;
}

template class JpegCoder<ExactFloat>;
template class JpegCoder<SoftFloat>;

}  // namespace refold
