// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes choices of which most can be foreseen, in little more than those that
// cannot: each bit costs the less the more often it was so before, in the
// places like this one.
//
// One class writes and reads, so that the code which says what the choices are
// is there only once: each method takes the value and returns it when it
// writes, and returns the one that was written when it reads.
//
// Stored data depends on every number in here: a change makes another version
// of each format that uses it. Everything is done in integers, so that it is
// the same on every machine.
#ifndef REFOLD_CHOICE_CODER_H_
#define REFOLD_CHOICE_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/coder_range.h"

namespace refold {

class ChoiceCoder {
 public:
  // How many contexts a bit may have, and how many kinds of bits there are.
  static constexpr size_t kMostContexts = 6;
  static constexpr uint32_t kKinds = 64;

  // One that writes. It remembers 2^table_bits contexts.
  explicit ChoiceCoder(uint32_t table_bits);
  // One that reads what such a one wrote. Past the end it reads zeros, so
  // anything can be read, damaged or not.
  ChoiceCoder(uint32_t table_bits, std::span<const uint8_t> bytes);

  bool reads() const { return reads_; }

  // `kind` says what is chosen, and each of `contexts` something that the
  // choice may hang on.
  bool Bit(bool bit, uint32_t kind, std::span<const uint32_t> contexts);
  // One of which nothing is foreseen.
  bool PlainBit(bool bit);
  // The lowest `count` such bits.
  uint32_t Bits(uint32_t value, uint32_t count);
  // Small ones are short. It takes `kind` and the one after it.
  uint32_t Number(uint32_t value, uint32_t kind, uint32_t context);

  // What was written, at the end.
  std::vector<uint8_t> Finish();

 private:
  // How often a bit was 1.
  struct Counter {
    uint16_t chance = 1U << 15;
    uint16_t count = 0;
  };
  // Each context gives two opinions.
  using Weights = std::array<int32_t, 2 * kMostContexts>;

  bool Code(bool bit, uint16_t chance);
  uint8_t Next();

  bool reads_;
  std::vector<uint8_t> out_;
  std::span<const uint8_t> in_;
  CoderRange range_;
  uint32_t number_ = 0;
  uint32_t table_bits_;
  std::vector<Counter> table_;
  std::vector<Weights> weights_;
};

}  // namespace refold

#endif  // REFOLD_CHOICE_CODER_H_
