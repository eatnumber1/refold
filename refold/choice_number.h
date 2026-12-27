// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a ChoiceCoder writes numbers, as bits. It is apart from the coder so that
// it can be proven (refold/core/proof/choice_number_proof.cc).
#ifndef REFOLD_CHOICE_NUMBER_H_
#define REFOLD_CHOICE_NUMBER_H_

#include <array>
#include <bit>
#include <cstdint>

namespace refold {

// `coder` has the Bit and the PlainBit of a ChoiceCoder.
template <typename Coder>
uint32_t CodeBits(Coder &coder, uint32_t value, uint32_t count) {
  uint32_t result = 0;
  for (; count > 0; --count) {
    bool bit = coder.PlainBit((value >> (count - 1) & 1) != 0);
    result = result << 1 | (bit ? 1U : 0U);
  }
  return result;
}

template <typename Coder>
uint32_t CodeNumber(Coder &coder, uint32_t value, uint32_t kind,
                    uint32_t context) {
  // One more than it, so that it has a highest bit, is written as how many bits
  // are below that, and those.
  uint64_t more = uint64_t{value} + 1;
  uint32_t bits = static_cast<uint32_t>(std::bit_width(more)) - 1;
  uint32_t count = 0;
  while (count < 32) {
    std::array<uint32_t, 2> contexts = {context * 40 + count, count};
    if (!coder.Bit(count < bits, kind, contexts)) break;
    ++count;
  }
  uint64_t result = 1;
  for (uint32_t i = count; i > 0; --i) {
    bool bit = (more >> (i - 1) & 1) != 0;
    if (count - i < 2) {
      std::array<uint32_t, 1> contexts = {
          count * 8 + static_cast<uint32_t>(result & 3) + 4 * (count - i)};
      bit = coder.Bit(bit, kind + 1, contexts);
    } else {
      bit = coder.PlainBit(bit);
    }
    result = result << 1 | (bit ? 1U : 0U);
  }
  return static_cast<uint32_t>(result - 1);
}

}  // namespace refold

#endif  // REFOLD_CHOICE_NUMBER_H_
