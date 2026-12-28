// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The step of an arithmetic coder that takes one bit: the numbers that are left
// for what follows. It is apart from the coder so that it can be proven
// (refold/core/proof/coder_range_proof.cc).
#ifndef REFOLD_CODER_RANGE_H_
#define REFOLD_CODER_RANGE_H_

#include <algorithm>
#include <cstdint>

namespace refold {

// Every number from `low` to `high`, both included. They differ before each
// bit.
struct CoderRange {
  uint32_t low = 0;
  uint32_t high = 0xFFFF'FFFF;

  // How many of the numbers stand for a 1, less one, if that has `chance` of
  // 65,536.
  uint32_t Part(uint16_t chance) const {
    return static_cast<uint32_t>(uint64_t{high - low} * chance >> 16);
  }
  // The last number that stands for a 1. Whatever `part` is, both bits have a
  // number.
  uint32_t Split(uint32_t part) const {
    return low + std::min(part, high - low - 1);
  }
  // Leaves the numbers that stand for `bit`.
  void Take(bool bit, uint32_t split) {
    // Without a branch, since a processor could not foresee it.
    uint32_t if_one = bit ? ~0U : 0;
    high = (split & if_one) | (high & ~if_one);
    low = (low & if_one) | ((split + 1) & ~if_one);
  }
  // Whether all that are left have the same first byte, which then goes.
  bool HasByte() const { return (low ^ high) >> 24 == 0; }
  void Shift() {
    low <<= 8;
    high = high << 8 | 0xFF;
  }
  // The first byte of a number that is left, if the others are 0.
  uint8_t LastByte() const {
    return static_cast<uint8_t>(low == 0 ? 0 : (low >> 24) + 1);
  }
};

}  // namespace refold

#endif  // REFOLD_CODER_RANGE_H_
