// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_huffman.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

bool JpegHuffmanCode::Set(std::span<const uint8_t> counts,
                          std::span<const uint8_t> symbols,
                          uint8_t most_symbol) {
  *this = {};
  uint32_t code = 0;
  size_t used = 0;
  for (size_t i = 0; i < kMostJpegCodeBits; ++i) {
    uint32_t bits = static_cast<uint32_t>(i) + 1;
    code <<= 1;
    firsts_.at(i) = used;
    for (size_t left = counts[i]; left > 0; --left, ++used, ++code) {
      // T.81 leaves the code of only ones out, but not all encoders do.
      if (code >= 1U << bits || used == symbols.size()) return false;
      uint8_t symbol = symbols[used];
      if (symbol > most_symbol || codes_.at(symbol).bits != 0) return false;
      codes_.at(symbol) = {.code = code, .bits = bits};
      symbols_.at(used) = symbol;
    }
    // The first number of 16 bits that begins with no code so short.
    ends_.at(i) = code << (kMostJpegCodeBits - bits);
  }
  return used > 0;
}

JpegHuffmanCode::Found JpegHuffmanCode::Find(uint32_t next) const {
  for (size_t i = 0; i < kMostJpegCodeBits; ++i) {
    if (next >= ends_.at(i)) continue;
    auto bits = static_cast<uint32_t>(i) + 1;
    uint32_t shift = static_cast<uint32_t>(kMostJpegCodeBits) - bits;
    uint32_t before = i == 0 ? 0 : ends_.at(i - 1);
    return {.symbol = symbols_.at(firsts_.at(i) + ((next - before) >> shift)),
            .bits = bits};
  }
  return {};
}

}  // namespace refold
