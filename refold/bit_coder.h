// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes bits in as little as their chances allow, and reads them again: the
// arithmetic coder that ChoiceCoder and MixingCoder share. Where the chances
// come from is for them to say.
#ifndef REFOLD_BIT_CODER_H_
#define REFOLD_BIT_CODER_H_

#include <cstdint>
#include <span>
#include <vector>

#include "refold/coder_range.h"

namespace refold {

class BitCoder {
 public:
  // One that writes.
  BitCoder() = default;
  // One that reads what such a one wrote, if it is given the same chances. Past
  // the end it reads zeros, so anything can be read, damaged or not.
  explicit BitCoder(std::span<const uint8_t> bytes);

  bool reads() const { return reads_; }
  // `chance` is that of a 1, of 65,536. Returns the bit that was written, and
  // looks at `bit` only to write it.
  bool Code(bool bit, uint16_t chance);
  // What was written, at the end.
  std::vector<uint8_t> Finish();

 private:
  uint8_t Next();

  bool reads_ = false;
  std::vector<uint8_t> out_;
  std::span<const uint8_t> in_;
  CoderRange range_;
  uint32_t number_ = 0;
};

}  // namespace refold

#endif  // REFOLD_BIT_CODER_H_
