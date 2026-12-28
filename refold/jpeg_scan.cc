// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scan.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/algorithm/container.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"
#include "refold/lossless_jpeg_step.h"

namespace refold {
namespace {

constexpr uint8_t kBaselineFrame = 0xC0;
constexpr uint8_t kExtendedFrame = 0xC1;
constexpr uint8_t kHuffmanTables = 0xC4;
constexpr uint8_t kFirstRestart = 0xD0;
constexpr uint8_t kScan = 0xDA;
constexpr uint8_t kQuantizers = 0xDB;
constexpr uint8_t kRestartInterval = 0xDD;
constexpr uint8_t kFirstApplication = 0xE0;

constexpr size_t kTables = 4;
// T.81 has no more in an MCU of a scan with several components.
constexpr uint32_t kMostBlocksInMcu = 10;
// Sixteen zeros.
constexpr uint32_t kManyZeros = 0xF0;
constexpr uint32_t kEndOfBlock = 0x00;
// How many bits the first number of a block has may be so many, and those of
// another number are the lowest 4 of its symbol.
constexpr uint8_t kMostFirstBits = 15;

uint32_t Short(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint32_t>(bytes[at]) << 8 | bytes[at + 1];
}

// A segment, from its marker on.
struct Segment {
  uint8_t marker = 0;
  std::span<const uint8_t> payload;
  size_t size = 0;
};
constexpr size_t kSegmentBegin = 4;

// nullopt if `bytes` do not begin with a whole one.
std::optional<Segment> ReadSegment(std::span<const uint8_t> bytes) {
  if (bytes.size() < kSegmentBegin || bytes[0] != 0xFF) return std::nullopt;
  uint8_t marker = bytes[1];
  // The others have no length, or are none.
  bool has_length = marker >= kBaselineFrame && marker < 0xFF &&
                    (marker < kFirstRestart || marker >= kScan);
  size_t size = 2 + size_t{Short(bytes, 2)};
  if (!has_length || size < kSegmentBegin || size > bytes.size()) {
    return std::nullopt;
  }
  return Segment{.marker = marker,
                 .payload = bytes.subspan(kSegmentBegin, size - kSegmentBegin),
                 .size = size};
}

// What the segments so far said.
class Headers {
 public:
  // False if it is not known.
  bool Take(const Segment &segment) {
    std::span<const uint8_t> payload = segment.payload;
    switch (segment.marker) {
      case kQuantizers:
        return TakeQuantizers(payload);
      case kHuffmanTables:
        return TakeCodes(payload);
      case kBaselineFrame:
      case kExtendedFrame:
        return TakeFrame(payload);
      case kRestartInterval:
        if (payload.size() != 2) return false;
        scan_.restart_interval = Short(payload, 0);
        return true;
      case kScan:
        return TakeScan(payload);
      default:
        // Those of applications, and comments, say nothing about the scan.
        return segment.marker >= kFirstApplication;
    }
  }

  // After the segment that begins the scan.
  JpegScan Finish() {
    for (size_t i = 0; i < components_.size(); ++i) {
      scan_.layout.components[i].quantizers =
          quantizers_.at(components_[i].quantizers);
    }
    return scan_;
  }

 private:
  bool TakeQuantizers(std::span<const uint8_t> left) {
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

  bool TakeCodes(std::span<const uint8_t> left) {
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

  bool TakeFrame(std::span<const uint8_t> payload) {
    if (!components_.empty() || payload.size() < 6 || payload[0] != 8) {
      return false;
    }
    uint32_t rows = Short(payload, 1);
    uint32_t columns = Short(payload, 3);
    size_t count = payload[5];
    if (rows == 0 || columns == 0 || count == 0 ||
        count > kMostJpegComponents || payload.size() != 6 + 3 * count) {
      return false;
    }
    uint32_t most_across = 1;
    uint32_t most_down = 1;
    for (size_t i = 0; i < count; ++i) {
      std::span<const uint8_t> of_one = payload.subspan(6 + 3 * i, 3);
      JpegComponent component = {.across = of_one[1] / 16U,
                                 .down = of_one[1] % 16U};
      if (component.across == 0 || component.across > 4 ||
          component.down == 0 || component.down > 4 || of_one[2] >= kTables) {
        return false;
      }
      // The blocks of a scan with one component are not grouped.
      if (count == 1) component = {};
      most_across = std::max(most_across, component.across);
      most_down = std::max(most_down, component.down);
      scan_.layout.components.push_back(component);
      components_.push_back({.id = of_one[0], .quantizers = of_one[2]});
    }
    auto side = static_cast<uint32_t>(kJpegBlockSide);
    scan_.layout.mcus_across =
        (columns + side * most_across - 1) / (side * most_across);
    scan_.layout.mcu_rows = (rows + side * most_down - 1) / (side * most_down);
    return scan_.layout.BlocksInMcu() <= kMostBlocksInMcu;
  }

  bool TakeScan(std::span<const uint8_t> payload) {
    size_t count = components_.size();
    if (count == 0 || payload.size() != 4 + 2 * count || payload[0] != count) {
      return false;
    }
    for (size_t i = 0; i < count; ++i) {
      std::span<const uint8_t> of_one = payload.subspan(1 + 2 * i, 2);
      size_t first = of_one[1] >> 4;
      size_t other = of_one[1] & 0xF;
      if (of_one[0] != components_[i].id || first >= kTables ||
          other >= kTables || !codes_[0].at(first).is_set() ||
          !codes_[1].at(other).is_set() ||
          !has_quantizers_.test(components_[i].quantizers)) {
        return false;
      }
      scan_.first_codes.push_back(codes_[0].at(first));
      scan_.other_codes.push_back(codes_[1].at(other));
    }
    // All 64 numbers of a block, with all of their bits.
    std::span<const uint8_t> part = payload.last(3);
    return part[0] == 0 && part[1] == kJpegBlock - 1 && part[2] == 0;
  }

  struct Component {
    uint8_t id = 0;
    size_t quantizers = 0;
  };

  JpegScan scan_;
  std::vector<Component> components_;
  std::array<std::array<uint16_t, kJpegBlock>, kTables> quantizers_ = {};
  std::bitset<kTables> has_quantizers_;
  // Those for the first number of a block, and for the others.
  std::array<std::array<JpegHuffmanCode, kTables>, 2> codes_;
};

// Writes the blocks of a scan. False if a number has no code.
class RowWriter {
 public:
  RowWriter(const JpegScan &scan, JpegScanState &state,
            std::vector<uint8_t> &out)
      : scan_(scan), state_(state), out_(out), bits_(out, state.left) {}

  void Restart(uint32_t number) {
    bits_.Fill(state_.fills_with_ones);
    out_.push_back(0xFF);
    out_.push_back(static_cast<uint8_t>(kFirstRestart + number % 8));
    state_.firsts = {};
  }

  bool Block(size_t component, const JpegBlock &block) {
    int16_t &first = state_.firsts.at(component);
    JpegDistance distance = JpegDistanceOf(static_cast<uint16_t>(block[0]),
                                           static_cast<uint16_t>(first));
    first = block[0];
    if (!Number(scan_.first_codes[component], 0, distance)) return false;
    const JpegHuffmanCode &code = scan_.other_codes[component];
    uint32_t zeros = 0;
    for (size_t z = 1; z < kJpegBlock; ++z) {
      int16_t value = block.at(kJpegZigzag.at(z));
      if (value == 0) {
        ++zeros;
        continue;
      }
      for (; zeros >= 16; zeros -= 16) {
        if (!Symbol(code, kManyZeros)) return false;
      }
      if (!Number(code, zeros << 4,
                  JpegDistanceOf(static_cast<uint16_t>(value), 0))) {
        return false;
      }
      zeros = 0;
    }
    return zeros == 0 || Symbol(code, kEndOfBlock);
  }

  // Ends the row, and the scan if this is the last.
  void Finish(bool is_last) {
    if (is_last) bits_.Fill(state_.fills_with_ones);
    state_.left = bits_.left();
  }

 private:
  bool Symbol(const JpegHuffmanCode &code, uint32_t symbol) {
    const JpegHuffmanCode::Code &found = code.Of(static_cast<uint8_t>(symbol));
    bits_.Put(found.code, found.bits);
    return found.bits != 0;
  }
  bool Number(const JpegHuffmanCode &code, uint32_t zeros,
              const JpegDistance &distance) {
    if (distance.bits == kMostJpegBits ||
        !Symbol(code, zeros | distance.bits)) {
      return false;
    }
    bits_.Put(distance.value, distance.bits);
    return true;
  }

  const JpegScan &scan_;
  JpegScanState &state_;
  std::vector<uint8_t> &out_;
  JpegBitsOut bits_;
};

}  // namespace

std::optional<size_t> JpegHeadersSize(std::span<const uint8_t> bytes) {
  bytes = bytes.first(std::min(bytes.size(), kMostJpegHeaders));
  // Pictures have some ten. Whoever looks for headers everywhere has to be done
  // soon where there are none.
  constexpr size_t kMostSegments = 64;
  size_t size = 0;
  for (size_t i = 0; i < kMostSegments; ++i) {
    std::optional<Segment> segment = ReadSegment(bytes.subspan(size));
    if (!segment.has_value()) return std::nullopt;
    size += segment->size;
    if (segment->marker == kScan) return size;
  }
  return std::nullopt;
}

std::optional<JpegScan> ReadJpegHeaders(std::span<const uint8_t> headers) {
  if (JpegHeadersSize(headers) != headers.size()) return std::nullopt;
  Headers read;
  while (!headers.empty()) {
    std::optional<Segment> segment = ReadSegment(headers);
    if (!segment.has_value() || !read.Take(*segment)) return std::nullopt;
    headers = headers.subspan(segment->size);
  }
  return read.Finish();
}

bool WriteJpegRow(const JpegScan &scan, uint32_t row_number,
                  const JpegMcuRow &row, JpegScanState &state,
                  std::vector<uint8_t> &out) {
  const JpegLayout &layout = scan.layout;
  if (row_number >= layout.mcu_rows || state.left.count >= 8 ||
      state.left.bits >> state.left.count != 0) {
    return false;
  }
  RowWriter writer(scan, state, out);
  uint32_t mcu = row_number * layout.mcus_across;
  for (uint32_t x = 0; x < layout.mcus_across; ++x, ++mcu) {
    if (scan.restart_interval != 0 && mcu != 0 &&
        mcu % scan.restart_interval == 0) {
      writer.Restart(mcu / scan.restart_interval - 1);
    }
    for (size_t i = 0; i < layout.components.size(); ++i) {
      const JpegComponent &component = layout.components[i];
      for (uint32_t down = 0; down < component.down; ++down) {
        for (uint32_t across = 0; across < component.across; ++across) {
          if (!writer.Block(
                  i, row.At(layout, i, x * component.across + across, down))) {
            return false;
          }
        }
      }
    }
  }
  writer.Finish(row_number + 1 == layout.mcu_rows);
  return true;
}

}  // namespace refold
