// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/bit_coder.h"

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace refold {

BitCoder::BitCoder(std::span<const uint8_t> bytes) : reads_(true), in_(bytes) {
  for (int i = 0; i < 4; ++i) number_ = number_ << 8 | Next();
}

uint8_t BitCoder::Next() {
  if (in_.empty()) return 0;
  uint8_t byte = in_.front();
  in_ = in_.subspan(1);
  return byte;
}

bool BitCoder::Code(bool bit, uint16_t chance) {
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

std::vector<uint8_t> BitCoder::Finish() {
  uint8_t last = range_.LastByte();
  if (last != 0) out_.push_back(last);
  return std::exchange(out_, {});
}

}  // namespace refold
