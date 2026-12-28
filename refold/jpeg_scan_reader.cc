// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scan_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_scan.h"
#include "refold/lossless_jpeg_step.h"

namespace refold {
namespace {

constexpr uint64_t kRead = uint64_t{64} << 10;

}  // namespace

absl::StatusOr<std::optional<uint8_t>> JpegScanReader::NextByte() {
  if (place_ == read_.size()) {
    place_ = 0;
    read_.resize(std::min(kRead, file_.size() - next_));
    if (read_.empty()) return std::nullopt;
    RETURN_IF_ERROR(file_.ReadAt(next_, read_));
    next_ += read_.size();
  }
  return read_[place_++];
}

absl::StatusOr<uint32_t> JpegScanReader::Next16() {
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

void JpegScanReader::EndByte() {
  uint32_t left = (count_ - made_up_) % 8;
  if (left == 0 || count_ < made_up_) return;
  uint64_t filled = window_ >> (count_ - left) & ((1U << left) - 1);
  fills_with_ones_ = filled != 0;
}

absl::StatusOr<bool> JpegScanReader::Restart() {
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
  firsts_ = {};
  return true;
}

absl::StatusOr<bool> JpegScanReader::ReadBlock(size_t component,
                                               JpegBlock &block) {
  JpegDistance distance;
  auto read_value = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(uint32_t next, Next16());
    distance.value = next >> (16 - distance.bits);
    Skip(distance.bits);
    return absl::OkStatus();
  };
  auto is_known = [](int16_t value) { return std::abs(value) < kJpegLimit; };

  block.fill(0);
  ASSIGN_OR_RETURN(uint32_t next, Next16());
  JpegHuffmanCode::Found found = scan_.first_codes[component].Find(next);
  if (found.bits == 0) return false;
  Skip(found.bits);
  distance.bits = found.symbol;
  RETURN_IF_ERROR(read_value());
  int16_t &first = firsts_.at(component);
  first = static_cast<int16_t>(
      JpegSampleAt(distance, static_cast<uint16_t>(first)));
  if (!is_known(first)) return false;
  block[0] = first;

  for (size_t z = 1; z < kJpegBlock; ++z) {
    ASSIGN_OR_RETURN(next, Next16());
    found = scan_.other_codes[component].Find(next);
    if (found.bits == 0) return false;
    Skip(found.bits);
    uint32_t zeros = found.symbol >> 4;
    distance.bits = found.symbol & 0xF;
    // Up to 14 zeros and no number mean something else in other scans. Here
    // they end the block, and it will not be written so again.
    if (distance.bits == 0 && zeros != 15) break;
    z += zeros;
    if (z >= kJpegBlock) return false;
    if (distance.bits == 0) continue;
    RETURN_IF_ERROR(read_value());
    auto value = static_cast<int16_t>(JpegSampleAt(distance, 0));
    if (!is_known(value)) return false;
    block.at(kJpegZigzag.at(z)) = value;
  }
  // Not from bits that are made up.
  return count_ >= made_up_;
}

absl::StatusOr<bool> JpegScanReader::ReadRow(JpegMcuRow &row) {
  const JpegLayout &layout = scan_.layout;
  for (uint32_t x = 0; x < layout.mcus_across; ++x, ++mcu_) {
    if (scan_.restart_interval != 0 && mcu_ != 0 &&
        mcu_ % scan_.restart_interval == 0) {
      ASSIGN_OR_RETURN(bool restarts, Restart());
      if (!restarts) return false;
    }
    for (size_t i = 0; i < layout.components.size(); ++i) {
      const JpegComponent &component = layout.components[i];
      for (uint32_t down = 0; down < component.down; ++down) {
        for (uint32_t across = 0; across < component.across; ++across) {
          ASSIGN_OR_RETURN(
              bool is_read,
              ReadBlock(
                  i, row.At(layout, i, x * component.across + across, down)));
          if (!is_read) return false;
        }
      }
    }
  }
  if (mcu_ == layout.mcu_rows * layout.mcus_across) EndByte();
  return true;
}

}  // namespace refold
