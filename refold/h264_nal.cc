// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_nal.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace refold {

bool NalEscaper::Step(uint8_t byte) {
  bool escape = zeros_ == 2 && byte <= 3;
  if (escape) zeros_ = 0;
  zeros_ = byte == 0 ? static_cast<uint8_t>(zeros_ + 1) : uint8_t{0};
  return escape;
}

NalUnescaper::Byte NalUnescaper::Step(uint8_t byte) {
  if (after_escape_ && byte > 3) return Byte::kWrong;
  after_escape_ = false;
  if (zeros_ == 2) {
    if (byte < 3) return Byte::kWrong;
    zeros_ = 0;
    after_escape_ = byte == 3;
    return after_escape_ ? Byte::kEscape : Byte::kPayload;
  }
  zeros_ = byte == 0 ? static_cast<uint8_t>(zeros_ + 1) : uint8_t{0};
  return Byte::kPayload;
}

std::optional<std::vector<uint8_t>> UnescapeNal(std::span<const uint8_t> unit) {
  std::vector<uint8_t> payload;
  payload.reserve(unit.size());
  NalUnescaper unescaper;
  for (uint8_t byte : unit) {
    switch (unescaper.Step(byte)) {
      case NalUnescaper::Byte::kPayload:
        payload.push_back(byte);
        break;
      case NalUnescaper::Byte::kEscape:
        break;
      case NalUnescaper::Byte::kWrong:
        return std::nullopt;
    }
  }
  if (!unescaper.CanEnd()) return std::nullopt;
  return payload;
}

std::vector<uint8_t> EscapeNal(std::span<const uint8_t> payload) {
  std::vector<uint8_t> unit;
  unit.reserve(payload.size() + payload.size() / 64);
  NalEscaper escaper;
  for (uint8_t byte : payload) {
    if (escaper.Step(byte)) unit.push_back(3);
    unit.push_back(byte);
  }
  if (escaper.AtEnd()) unit.push_back(3);
  return unit;
}

}  // namespace refold
