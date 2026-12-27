// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/hash.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "blake3.h"

namespace refold {

std::array<uint8_t, BLAKE3_OUT_LEN> Blake3::Digest() const {
  std::array<uint8_t, BLAKE3_OUT_LEN> hash{};
  blake3_hasher_finalize(&hasher_, hash.data(), hash.size());
  return hash;
}

std::string Blake3::Hex() const {
  std::string text;
  constexpr std::string_view kDigits = "0123456789abcdef";
  for (uint8_t byte : Digest()) {
    text.push_back(kDigits[byte >> 4]);
    text.push_back(kDigits[byte & 0xF]);
  }
  return text;
}

}  // namespace refold
