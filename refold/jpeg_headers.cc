// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_headers.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/algorithm/container.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"

namespace refold {
namespace {

constexpr uint8_t kBaselineFrame = 0xC0;
constexpr uint8_t kExtendedFrame = 0xC1;
constexpr uint8_t kProgressiveFrame = 0xC2;
constexpr uint8_t kHuffmanTables = 0xC4;
constexpr uint8_t kQuantizers = 0xDB;
constexpr uint8_t kRestartInterval = 0xDD;
constexpr uint8_t kFirstApplication = 0xE0;

constexpr size_t kSegmentBegin = 4;
// T.81 has no more in an MCU of a scan with several components.
constexpr uint32_t kMostBlocksInMcu = 10;
// How many bits the first number of a block has may be so many, and those of
// another number are the lowest 4 of its symbol.
constexpr uint8_t kMostFirstBits = 15;
// No number has more bits that a later scan could add.
constexpr uint32_t kMostLow = 13;

uint32_t Short(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint32_t>(bytes[at]) << 8 | bytes[at + 1];
}

uint32_t DividedUp(uint32_t number, uint32_t by) {
  return (number + by - 1) / by;
}

}  // namespace

std::optional<JpegSegment> ReadJpegSegment(std::span<const uint8_t> bytes) {
  if (bytes.size() < kSegmentBegin || bytes[0] != 0xFF) return std::nullopt;
  uint8_t marker = bytes[1];
  // The others have no length, or are none.
  bool has_length = marker >= kBaselineFrame && marker < 0xFF &&
                    (marker < kFirstJpegRestart || marker >= kJpegScanMarker);
  size_t size = 2 + size_t{Short(bytes, 2)};
  if (!has_length || size < kSegmentBegin || size > bytes.size()) {
    return std::nullopt;
  }
  return JpegSegment{
      .marker = marker,
      .payload = bytes.subspan(kSegmentBegin, size - kSegmentBegin),
      .size = size};
}

bool JpegHeaders::Take(const JpegSegment &segment) {
  std::span<const uint8_t> payload = segment.payload;
  switch (segment.marker) {
    case kQuantizers:
      return TakeQuantizers(payload);
    case kHuffmanTables:
      return TakeCodes(payload);
    case kBaselineFrame:
    case kExtendedFrame:
    case kProgressiveFrame:
      is_progressive_ = segment.marker == kProgressiveFrame;
      return TakeFrame(payload);
    case kRestartInterval:
      if (payload.size() != 2) return false;
      restart_interval_ = Short(payload, 0);
      return true;
    case kJpegScanMarker:
      return TakeScan(payload);
    default:
      // Those of applications, and comments, say nothing about a scan.
      return segment.marker >= kFirstApplication;
  }
}

JpegLayout JpegHeaders::Layout() const {
  JpegLayout layout = layout_;
  for (size_t i = 0; i < components_.size(); ++i) {
    layout.components[i].quantizers = quantizers_.at(components_[i].quantizers);
  }
  return layout;
}

bool JpegHeaders::HasQuantizers() const {
  return absl::c_all_of(components_, [&](const Component &component) {
    return has_quantizers_.test(component.quantizers);
  });
}

bool JpegHeaders::TakeQuantizers(std::span<const uint8_t> left) {
  while (!left.empty()) {
    size_t bytes = left[0] >> 4 == 0 ? 1 : 2;
    size_t index = left[0] & 0xF;
    size_t size = 1 + bytes * kJpegBlock;
    if (left[0] >> 4 > 1 || index >= kTables || left.size() < size) {
      return false;
    }
    for (size_t z = 0; z < kJpegBlock; ++z) {
      quantizers_.at(index).at(kJpegZigzag.at(z)) = static_cast<uint16_t>(
          bytes == 1 ? left[1 + z] : Short(left, 1 + 2 * z));
    }
    has_quantizers_.set(index);
    left = left.subspan(size);
  }
  return true;
}

bool JpegHeaders::TakeCodes(std::span<const uint8_t> left) {
  while (!left.empty()) {
    if (left.size() < 1 + kMostJpegCodeBits) return false;
    size_t use = left[0] >> 4;
    size_t index = left[0] & 0xF;
    std::span<const uint8_t> counts = left.subspan(1, kMostJpegCodeBits);
    left = left.subspan(1 + kMostJpegCodeBits);
    size_t symbols = absl::c_accumulate(counts, size_t{0});
    if (use >= codes_.size() || index >= kTables || symbols > left.size() ||
        !codes_.at(use).at(index).Set(counts, left.first(symbols),
                                      use == 0 ? kMostFirstBits : 0xFF)) {
      return false;
    }
    left = left.subspan(symbols);
  }
  return true;
}

bool JpegHeaders::TakeFrame(std::span<const uint8_t> payload) {
  if (!components_.empty() || payload.size() < 6 || payload[0] != 8) {
    return false;
  }
  rows_ = Short(payload, 1);
  columns_ = Short(payload, 3);
  size_t count = payload[5];
  if (rows_ == 0 || columns_ == 0 || count == 0 ||
      count > kMostJpegComponents || payload.size() != 6 + 3 * count) {
    return false;
  }
  for (size_t i = 0; i < count; ++i) {
    std::span<const uint8_t> of_one = payload.subspan(6 + 3 * i, 3);
    JpegComponent component = {.across = of_one[1] / 16U,
                               .down = of_one[1] % 16U};
    if (component.across == 0 || component.across > 4 || component.down == 0 ||
        component.down > 4 || of_one[2] >= kTables) {
      return false;
    }
    // The blocks of a scan with one component are not grouped.
    if (count == 1) component = {};
    most_across_ = std::max(most_across_, component.across);
    most_down_ = std::max(most_down_, component.down);
    layout_.components.push_back(component);
    components_.push_back({.id = of_one[0], .quantizers = of_one[2]});
  }
  auto side = static_cast<uint32_t>(kJpegBlockSide);
  layout_.mcus_across = DividedUp(columns_, side * most_across_);
  layout_.mcu_rows = DividedUp(rows_, side * most_down_);
  return layout_.BlocksInMcu() <= kMostBlocksInMcu;
}

bool JpegHeaders::TakeScan(std::span<const uint8_t> payload) {
  if (payload.size() < 4 || payload[0] == 0 ||
      payload[0] > components_.size() ||
      payload.size() != 4 + 2 * size_t{payload[0]}) {
    return false;
  }
  std::span<const uint8_t> part = payload.last(3);
  scan_ = {.components = {},
           .first = part[0],
           .last = part[1],
           .high = part[2] / 16U,
           .low = part[2] % 16U,
           .restart_interval = restart_interval_};
  size_t next = 0;
  for (size_t i = 0; i < payload[0]; ++i) {
    std::span<const uint8_t> of_one = payload.subspan(1 + 2 * i, 2);
    // They come in the order of the frame.
    while (next < components_.size() && components_[next].id != of_one[0]) {
      ++next;
    }
    size_t first = of_one[1] >> 4;
    size_t other = of_one[1] & 0xF;
    if (next == components_.size() || first >= kTables || other >= kTables) {
      return false;
    }
    const JpegComponent &component = layout_.components[next];
    auto side = static_cast<uint32_t>(kJpegBlockSide);
    scan_.components.push_back(
        {.index = next,
         .blocks_across = DividedUp(
             DividedUp(columns_ * component.across, most_across_), side),
         .blocks_down =
             DividedUp(DividedUp(rows_ * component.down, most_down_), side),
         .first_code = codes_[0].at(first),
         .other_code = codes_[1].at(other)});
    ++next;
  }
  if (!is_progressive_) {
    return scan_.first == 0 && scan_.last == kJpegBlock - 1 &&
           scan_.high == 0 && scan_.low == 0;
  }
  // The first numbers of blocks have scans of their own, and the others have
  // one for each component.
  return (scan_.first == 0
              ? scan_.last == 0
              : scan_.last >= scan_.first && scan_.last < kJpegBlock &&
                    scan_.components.size() == 1) &&
         scan_.low <= kMostLow &&
         (scan_.high == 0 || scan_.high == scan_.low + 1);
}

}  // namespace refold
