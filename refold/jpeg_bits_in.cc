// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_bits_in.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

constexpr uint64_t kRead = uint64_t{64} << 10;

}  // namespace

absl::StatusOr<std::optional<uint8_t>> JpegBitsIn::NextByte() {
  if (place_ == read_.size()) {
    place_ = 0;
    read_.resize(std::min(kRead, file_.size() - next_));
    if (read_.empty()) return std::nullopt;
    RETURN_IF_ERROR(file_.ReadAt(next_, read_));
    next_ += read_.size();
  }
  return read_[place_++];
}

absl::StatusOr<uint32_t> JpegBitsIn::Next16() {
  while (count_ < 16) {
    std::optional<uint8_t> byte;
    if (made_up_ == 0) {
      ASSIGN_OR_RETURN(byte, NextByte());
      if (byte == 0xFF) {
        // A zero follows, or it is a marker, of which Restart takes the rest.
        ASSIGN_OR_RETURN(std::optional<uint8_t> second, NextByte());
        if (second != 0) {
          byte = std::nullopt;
          if (second.has_value()) --place_;
        }
      }
    }
    if (!byte.has_value()) made_up_ += 8;
    window_ = window_ << 8 | byte.value_or(0);
    count_ += 8;
  }
  return static_cast<uint32_t>(window_ >> (count_ - 16)) & 0xFFFF;
}

void JpegBitsIn::EndByte() {
  uint32_t left = (count_ - made_up_) % 8;
  if (left == 0 || count_ < made_up_) return;
  uint64_t filled = window_ >> (count_ - left) & ((1U << left) - 1);
  fills_with_ones_ = filled != 0;
}

absl::StatusOr<uint32_t> JpegBitsIn::Take(uint32_t bits) {
  ASSIGN_OR_RETURN(uint32_t next, Next16());
  Skip(bits);
  return next >> (16 - bits);
}

absl::StatusOr<bool> JpegBitsIn::Restart() {
  // Up to the marker, if it was not reached yet.
  RETURN_IF_ERROR(Next16().status());
  if (made_up_ == 0 || count_ < made_up_ || count_ - made_up_ >= 8) {
    return false;
  }
  EndByte();
  // Which marker it is shows when the scan is written again.
  RETURN_IF_ERROR(NextByte().status());
  window_ = 0;
  count_ = 0;
  made_up_ = 0;
  return true;
}

absl::StatusOr<std::optional<uint64_t>> JpegBitsIn::End() {
  RETURN_IF_ERROR(Next16().status());
  if (made_up_ == 0 || count_ < made_up_ || count_ - made_up_ >= 8) {
    return std::nullopt;
  }
  EndByte();
  uint64_t place = next_ - read_.size() + place_;
  // The first byte of the marker was taken.
  return place == file_.size() ? place : place - 1;
}

}  // namespace refold
