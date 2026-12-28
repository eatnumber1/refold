// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/slice_items.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace refold {

SliceItems::~SliceItems() = default;

std::vector<uint8_t> SliceItems::Header(std::span<const uint8_t> header,
                                        size_t most) {
  uint8_t first = Byte(header.empty() ? 0 : header[0], {0, last_first_});
  std::vector<uint8_t> &last = last_headers_[TypeOf(first)];
  uint32_t size = Number(static_cast<uint32_t>(header.size()), kHeaderSize,
                         last_header_size_);
  if (size == 0 || size > most) return {};
  std::vector<uint8_t> result = {first};
  for (uint32_t i = 1; i < size; ++i) {
    uint32_t before = i < last.size() ? last[i] : 256U;
    uint32_t place = std::min(i, 63U) * 257 + before;
    result.push_back(Byte(i < header.size() ? header[i] : 0,
                          {i, place, place * 256 + result.back()}));
  }
  last_first_ = first;
  last = result;
  return result;
}

uint8_t SliceItems::Byte(uint8_t value,
                         std::initializer_list<uint32_t> contexts) {
  std::array<uint32_t, 3> all = {};
  // The bits so far, behind a 1.
  uint32_t node = 1;
  for (uint32_t i = 8; i > 0; --i) {
    size_t count = 0;
    for (uint32_t context : contexts) all[count++] = context * 256 + node;
    bool bit = Code((value >> (i - 1) & 1) != 0, kHeaderByte,
                    std::span(all).first(count));
    node = node * 2 + (bit ? 1 : 0);
  }
  return static_cast<uint8_t>(node);
}

uint32_t SliceItems::Number(uint32_t value, uint32_t kind, uint32_t &last) {
  if (Bit(value == last, kind, {0, last})) return last;
  auto bits = static_cast<uint32_t>(std::bit_width(value));
  uint32_t count = 0;
  while (count < 32 && Bit(count < bits, kind + 1, {count})) ++count;
  uint32_t result = count == 0 ? 0 : 1;
  for (uint32_t i = count; i > 1; --i) {
    bool bit = (value >> (i - 2) & 1) != 0;
    bit = Bit(bit, kind + 2, {count * 64 + i, result});
    result = result * 2 + (bit ? 1 : 0);
  }
  last = result;
  return result;
}

}  // namespace refold
