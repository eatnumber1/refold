// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of a NAL unit of H.264 or H.265 and those of its payload. So that
// no payload looks like the start of a unit, a byte 3 is put into it after each
// two zeros that a byte of 3 or less follows (ITU-T H.264, 7.4.1).
#ifndef REFOLD_H264_NAL_H_
#define REFOLD_H264_NAL_H_

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace refold {

class NalEscaper {
 public:
  // Whether a 3 goes before `byte`, the next one of the payload.
  bool Step(uint8_t byte);
  // Whether a 3 goes after the last byte.
  bool AtEnd() const { return zeros_ == 2; }

 private:
  // How many of the last bytes are zero, up to 2.
  uint8_t zeros_ = 0;
};

class NalUnescaper {
 public:
  enum class Byte : uint8_t {
    kPayload,
    // It was put in.
    kEscape,
    // NalEscaper would not have made this.
    kWrong
  };

  // What `byte`, the next one of the unit, is. Not to be called after kWrong.
  Byte Step(uint8_t byte);
  // Whether NalEscaper would have ended here.
  bool CanEnd() const { return zeros_ < 2; }

 private:
  uint8_t zeros_ = 0;
  bool after_escape_ = false;
};

// The payload, if EscapeNal makes `unit` of it again.
std::optional<std::vector<uint8_t>> UnescapeNal(std::span<const uint8_t> unit);

std::vector<uint8_t> EscapeNal(std::span<const uint8_t> payload);

}  // namespace refold

#endif  // REFOLD_H264_NAL_H_
