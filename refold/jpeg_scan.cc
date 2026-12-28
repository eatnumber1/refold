// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_numbers_out.h"

namespace refold {
namespace {

constexpr uint32_t kEndOfBlock = 0x00;

// Writes the blocks of a scan. False if a number has no code.
class RowWriter {
 public:
  RowWriter(const JpegScan &scan, JpegScanState &state,
            std::vector<uint8_t> &out)
      : scan_(scan), out_(out, state) {}

  void Restart(uint32_t number) { out_.Restart(number); }

  bool Block(size_t component, const JpegBlock &block) {
    if (!out_.First(scan_.first_codes[component], component, block[0])) {
      return false;
    }
    const JpegHuffmanCode &code = scan_.other_codes[component];
    uint32_t zeros = 0;
    for (size_t z = 1; z < kJpegBlock; ++z) {
      int16_t value = block.at(kJpegZigzag.at(z));
      if (value == 0) {
        ++zeros;
        continue;
      }
      if (!out_.Other(code, zeros, value)) return false;
      zeros = 0;
    }
    return zeros == 0 || out_.Symbol(code, kEndOfBlock);
  }

  // Ends the row, and the scan if this is the last.
  void Finish(bool is_last) { out_.Finish(is_last); }

 private:
  const JpegScan &scan_;
  JpegNumbersOut out_;
};

}  // namespace

std::optional<size_t> JpegHeadersSize(std::span<const uint8_t> bytes) {
  bytes = bytes.first(std::min(bytes.size(), kMostJpegHeaders));
  // Pictures have some ten. Whoever looks for headers everywhere has to be done
  // soon where there are none.
  constexpr size_t kMostSegments = 64;
  size_t size = 0;
  for (size_t i = 0; i < kMostSegments; ++i) {
    std::optional<JpegSegment> segment = ReadJpegSegment(bytes.subspan(size));
    if (!segment.has_value()) return std::nullopt;
    size += segment->size;
    if (segment->marker == kJpegScanMarker) return size;
  }
  return std::nullopt;
}

std::optional<JpegScan> ReadJpegHeaders(std::span<const uint8_t> headers) {
  if (JpegHeadersSize(headers) != headers.size()) return std::nullopt;
  JpegHeaders read;
  while (!headers.empty()) {
    std::optional<JpegSegment> segment = ReadJpegSegment(headers);
    if (!segment.has_value() || !read.Take(*segment)) return std::nullopt;
    headers = headers.subspan(segment->size);
  }
  const JpegPartScan &part = read.scan();
  JpegScan scan = {.layout = read.Layout(),
                   .first_codes = {},
                   .other_codes = {},
                   .restart_interval = part.restart_interval};
  if (read.is_progressive() || !read.HasQuantizers() ||
      part.components.size() != scan.layout.components.size()) {
    return std::nullopt;
  }
  for (const JpegPartScan::Component &component : part.components) {
    if (!component.first_code.is_set() || !component.other_code.is_set()) {
      return std::nullopt;
    }
    scan.first_codes.push_back(component.first_code);
    scan.other_codes.push_back(component.other_code);
  }
  return scan;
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
