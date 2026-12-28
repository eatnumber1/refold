// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of FastCoder, bit by bit: what its cells and weights say of a
// bit and learn from it, and how plain bits are packed into bytes. It is apart
// from the coder so that it can be proven (fast_step_count_proof.cc and
// plain_bits_proof.cc in refold/core/proof) or tried with all values
// (fast_step_test.cc).
//
// What is mixed is worked on four numbers at a time, in vectors that the
// compiler turns into the instructions of any processor. All of it is integers
// that cannot overflow. Stored data depends on every number in here.
#ifndef REFOLD_FAST_STEP_H_
#define REFOLD_FAST_STEP_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace refold {

using FourInt16 = int16_t __attribute__((ext_vector_type(4)));
using FourInt32 = int32_t __attribute__((ext_vector_type(4)));
using FourUint32 = uint32_t __attribute__((ext_vector_type(4)));
using EightUint16 = uint16_t __attribute__((ext_vector_type(8)));
using EightUint32 = uint32_t __attribute__((ext_vector_type(8)));

// How often a bit was 1, for a bit with one context: the chance, of 4,194,304,
// and how many bits there were.
class SingleCell {
 public:
  static constexpr uint32_t kCountBits = 10;
  static constexpr uint32_t kMostCount = (1U << kCountBits) - 1;
  static constexpr uint32_t kMostChance = (1U << (32 - kCountBits)) - 1;

  // Nothing was seen, and the chance is a half.
  constexpr SingleCell() = default;
  constexpr explicit SingleCell(uint32_t bits) : bits_(bits) {}

  constexpr uint32_t count() const { return bits_ & kMostCount; }
  constexpr uint32_t whole_chance() const { return bits_ >> kCountBits; }
  // Of 65,536.
  constexpr uint16_t chance() const {
    return static_cast<uint16_t>(bits_ >> 16);
  }
  // Moves the chance towards `bit` by `rate` of 65,536 of what is left to go.
  constexpr void Learn(bool bit, uint16_t rate) {
    uint32_t turn = bit ? kMostChance : 0;
    uint32_t left = whole_chance() ^ turn;
    // Of 16 bits of it, so that the product fits.
    left -= (left >> 6) * rate >> 10;
    bits_ = (left ^ turn) << kCountBits | std::min(count() + 1, kMostCount);
  }

 private:
  uint32_t bits_ = 1U << 31;
};
static_assert(sizeof(SingleCell) == 4);

// The rates of a SingleCell by its count: 1 / (n + 1.6), and at least a 256th.
using SingleRates = std::array<uint16_t, SingleCell::kMostCount + 1>;
constexpr SingleRates MakeSingleRates() {
  SingleRates rates = {};
  for (uint32_t n = 0; n < rates.size(); ++n) {
    rates[n] = static_cast<uint16_t>(std::max(655'360 / (10 * n + 16), 256U));
  }
  return rates;
}
inline constexpr SingleRates kSingleRates = MakeSingleRates();

// The same for a bit with three: over all the time (`slow`) and lately
// (`fast`), of 65,536, and how many bits there were.
class FastCell {
 public:
  static constexpr uint32_t kMostCount = 63;
  // The lowest one of the count.
  static constexpr uint32_t kOne = 1U << 16;

  // Nothing was seen, and both chances are a half.
  constexpr FastCell() = default;
  constexpr explicit FastCell(uint32_t bits) : bits_(bits) {}

  constexpr uint32_t bits() const { return bits_; }
  constexpr uint32_t slow() const { return bits_ & 0xFFFF; }
  // Only its highest 10 bits are kept.
  constexpr uint32_t fast() const { return bits_ >> 16 & 0xFFC0; }
  constexpr uint32_t count() const { return bits_ >> 16 & kMostCount; }
  // What both say together.
  constexpr uint16_t chance() const {
    return static_cast<uint16_t>((slow() + fast()) / 2);
  }

 private:
  uint32_t bits_ = 1U << 31 | 1U << 15;
};
static_assert(sizeof(FastCell) == 4);

// How far each chance moves with a bit, of 65,536, by how many were seen: the
// slow one by 1 / (n + 1.6), and by a two-hundredth in the end; the fast one by
// 1 / (n + 2), and by an eighth from the sixth on. They are where the chances
// are in a cell.
using FastRates = std::array<uint32_t, FastCell::kMostCount + 1>;
constexpr FastRates MakeFastRates() {
  FastRates rates = {};
  for (uint32_t n = 0; n < rates.size(); ++n) {
    uint32_t slow = n < FastCell::kMostCount ? 655'360 / (10 * n + 16) : 327;
    rates[n] = slow | 65'536 / std::min(n + 2, 8U) << 16;
  }
  return rates;
}
inline constexpr FastRates kFastRates = MakeFastRates();

// The bits of four cells after `bit`, of which each had the rates in `rates`.
inline FourUint32 LearnCells(bool bit, FourUint32 cells, FourUint32 rates) {
  // Turned over if the bit is 1, a chance is what is left to go.
  FourUint32 turn = bit ? ~0U : 0U;
  auto left = std::bit_cast<EightUint16>(cells ^ turn);
  left -= __builtin_convertvector(
      __builtin_convertvector(left, EightUint32) *
              __builtin_convertvector(std::bit_cast<EightUint16>(rates),
                                      EightUint32) >>
          16,
      EightUint16);
  constexpr uint32_t kCount = FastCell::kMostCount * FastCell::kOne;
  FourUint32 count = cells & kCount;
  count += std::bit_cast<FourUint32>(count != kCount) & FastCell::kOne;
  return ((std::bit_cast<FourUint32>(left) ^ turn) & ~kCount) | count;
}

// How many opinions are mixed: those of three cells, and one that never
// changes.
inline constexpr int16_t kFastConstant = 256;

// How much each opinion counts, of 16,384. At first the cells count alike, and
// the constant not at all.
struct alignas(8) FastWeights {
  static constexpr int kBits = 14;
  std::array<int16_t, 4> at = {5'461, 5'461, 5'461, 0};
};

// What the weights make of the opinions, which are logits between -2048 and
// 2047, times 2 to the power of FastWeights::kBits.
inline int32_t MixFour(FourInt16 opinions, FourInt16 weights) {
  return __builtin_reduce_add(__builtin_convertvector(opinions, FourInt32) *
                              __builtin_convertvector(weights, FourInt32));
}

// The weights moved towards the opinions that were right. `error` is how much
// more the bit was than its chance, of 65,536.
inline FourInt16 LearnWeights(FourInt16 opinions, int32_t error,
                                 FourInt16 weights) {
  auto force = static_cast<int16_t>(error * 10 >> 8);
  FourInt16 twice = __builtin_convertvector(
      __builtin_convertvector(opinions * int16_t{16}, FourInt32) *
              int32_t{force} >>
          16,
      FourInt16);
  // Half of it, rounded.
  return __builtin_elementwise_add_sat(
      weights, (twice >> int16_t{1}) + (twice & int16_t{1}));
}

// Bits on their way into bytes, or out of them, the highest first.
class PlainBits {
 public:
  // How many bits may be put in or taken out at once.
  static constexpr uint32_t kMost = 16;

  // Whoever writes puts bits in, and takes out each byte that is full. `value`
  // must have no more than `count` bits.
  constexpr void Put(uint32_t value, uint32_t count) {
    bits_ = bits_ << count | value;
    count_ += count;
  }
  constexpr bool HasByte() const { return count_ >= 8; }
  constexpr uint8_t TakeByte() {
    count_ -= 8;
    return static_cast<uint8_t>(bits_ >> count_);
  }

  // Whoever reads puts bytes in for as long as there are too few bits.
  constexpr bool Has(uint32_t count) const { return count_ >= count; }
  constexpr void PutByte(uint8_t byte) { Put(byte, 8); }
  constexpr uint32_t Take(uint32_t count) {
    count_ -= count;
    return bits_ >> count_ & ((1U << count) - 1);
  }

  uint32_t count() const { return count_; }

 private:
  // The lowest `count_` of them; what is above them was taken out.
  uint32_t bits_ = 0;
  uint32_t count_ = 0;
};

}  // namespace refold

#endif  // REFOLD_FAST_STEP_H_
