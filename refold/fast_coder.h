// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes choices like MixingCoder, with far less work for each bit, for data
// that has to be read as fast as a film plays: one context, or three with one
// set of weights, and next to no work for bits of which nothing is foreseen.
//
// Stored data depends on every number in here and in fast_step.h.
#ifndef REFOLD_FAST_CODER_H_
#define REFOLD_FAST_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "refold/coder_range.h"
#include "refold/fast_step.h"
#include "refold/logits.h"

namespace refold {

// The same lines write and read: each method takes the value and returns it
// when it writes, and returns the one that was written when it reads. What is
// learned from a bit is only what the reader knows too. Whoever codes owns the
// cells and weights, which must be new at the start and chosen in the same way
// both ways.
//
// What it writes are the bytes of the foreseen bits (CoderRange), and behind
// them those of the plain bits, the last one first. So nothing has to say where
// the ones end and the others begin.
template <bool kReads>
class FastCoder {
 public:
  static constexpr bool reads() { return kReads; }

  FastCoder()
    requires(!kReads)
  = default;
  // Reads what the other one wrote. Where bytes are missing it reads zeros, so
  // anything can be read, damaged or not.
  explicit FastCoder(std::span<const uint8_t> bytes)
    requires kReads
      : in_(bytes) {
    for (int i = 0; i < 4; ++i) number_ = number_ << 8 | Next();
  }

  // A bit with one context: what `cell` saw of it says all.
  [[gnu::always_inline]] bool Bit(bool bit, SingleCell &cell) {
    bit = Code(bit, cell.chance());
    cell.Learn(bit, kSingleRates[cell.count()]);
    return bit;
  }

  // One with three contexts. A cell that two of them share learns once.
  [[gnu::always_inline]] bool Bit(bool bit,
                                  const std::array<FastCell *, 3> &cells,
                                  FastWeights &weights) {
    FourUint32 bits = 0;
    FourUint32 rates = 0;
    FourInt16 opinions = kFastConstant;
    for (size_t i = 0; i < cells.size(); ++i) {
      FastCell cell = *cells[i];
      bits[i] = cell.bits();
      rates[i] = kFastRates[cell.count()];
      opinions[i] = static_cast<int16_t>(kLogitTables.LogitOf(cell.chance()));
    }
    std::array<int16_t, 4> &at = weights.at;
    FourInt16 before = {at[0], at[1], at[2], at[3]};
    uint16_t chance = kLogitTables.ChanceOf(MixFour(opinions, before) >>
                                            FastWeights::kBits);
    // From here on `bit` is what the reader has too.
    bit = Code(bit, chance);
    FourInt16 after =
        LearnWeights(opinions, (bit ? 65'535 : 0) - chance, before);
    at = {after[0], after[1], after[2], after[3]};
    bits = LearnCells(bit, bits, rates);
    for (size_t i = 0; i < cells.size(); ++i) *cells[i] = FastCell(bits[i]);
    return bit;
  }

  // The lowest `count` bits of `value`, at most PlainBits::kMost, of which
  // nothing is foreseen.
  uint32_t Plain(uint32_t value, uint32_t count) {
    if constexpr (kReads) {
      while (!plain_.Has(count)) plain_.PutByte(Last());
      return plain_.Take(count);
    } else {
      value &= (1U << count) - 1;
      plain_.Put(value, count);
      while (plain_.HasByte()) plain_out_.push_back(plain_.TakeByte());
      return value;
    }
  }

  // What was written, at the end.
  std::vector<uint8_t> Finish()
    requires(!kReads)
  {
    // Whatever follows, the reader's number is then in the range.
    for (int shift = 24; shift >= 0; shift -= 8) {
      out_.push_back(static_cast<uint8_t>(range_.low >> shift));
    }
    if (plain_.count() > 0) Plain(0, 8 - plain_.count());
    out_.insert(out_.end(), plain_out_.rbegin(), plain_out_.rend());
    return std::exchange(out_, {});
  }

 private:
  // `chance` is that of a 1, of 65,536.
  bool Code(bool bit, uint16_t chance) {
    uint32_t split = range_.Split(range_.Part(chance));
    if constexpr (kReads) bit = number_ <= split;
    range_.Take(bit, split);
    while (range_.HasByte()) {
      if constexpr (kReads) {
        number_ = number_ << 8 | Next();
      } else {
        out_.push_back(static_cast<uint8_t>(range_.high >> 24));
      }
      range_.Shift();
    }
    return bit;
  }

  uint8_t Next() {
    if (in_.empty()) return 0;
    uint8_t byte = in_.front();
    in_ = in_.subspan(1);
    return byte;
  }
  uint8_t Last() {
    if (in_.empty()) return 0;
    uint8_t byte = in_.back();
    in_ = in_.first(in_.size() - 1);
    return byte;
  }

  CoderRange range_;
  PlainBits plain_;
  // Of the one that writes.
  std::vector<uint8_t> out_;
  std::vector<uint8_t> plain_out_;
  // Of the one that reads: what is left between both ends, and the 4 bytes of
  // which it looks for the range.
  std::span<const uint8_t> in_;
  uint32_t number_ = 0;
};
using FastWriter = FastCoder<false>;
using FastReader = FastCoder<true>;

}  // namespace refold

#endif  // REFOLD_FAST_CODER_H_
