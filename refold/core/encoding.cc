// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/encoding.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace refold {
namespace {

constexpr int kByteBits = 8;

}  // namespace

void AppendNumber(std::string &out, uint64_t number) {
  for (size_t i = 0; i < sizeof(number); ++i) {
    out.push_back(static_cast<char>(number & 0xFF));
    number >>= kByteBits;
  }
}

void AppendText(std::string &out, std::string_view text) {
  AppendNumber(out, text.size());
  out += text;
}

std::string_view Decoder::Bytes(uint64_t count) {
  if (count > left.size()) {
    ok = false;
    left = {};
    return {};
  }
  std::string_view bytes = left.substr(0, static_cast<size_t>(count));
  left.remove_prefix(bytes.size());
  return bytes;
}

uint64_t Decoder::Number() {
  uint64_t number = 0;
  std::string_view bytes = Bytes(sizeof(number));
  for (size_t i = bytes.size(); i != 0; --i) {
    number = (number << kByteBits) | static_cast<uint8_t>(bytes[i - 1]);
  }
  return number;
}

uint32_t Decoder::Number32() {
  uint64_t number = Number();
  if (number > UINT32_MAX) ok = false;
  return static_cast<uint32_t>(number);
}

std::string_view Decoder::Text() { return Bytes(Number()); }

}  // namespace refold
