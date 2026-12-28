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

absl::StatusOr<bool> JpegScanReader::ReadBlock(size_t component,
                                               JpegBlock &block) {
  JpegDistance distance;
  auto read_value = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(distance.value, in_.Take(distance.bits));
    return absl::OkStatus();
  };
  auto is_known = [](int16_t value) { return std::abs(value) < kJpegLimit; };

  block.fill(0);
  ASSIGN_OR_RETURN(uint32_t next, in_.Next16());
  JpegHuffmanCode::Found found = scan_.first_codes[component].Find(next);
  if (found.bits == 0) return false;
  in_.Skip(found.bits);
  distance.bits = found.symbol;
  RETURN_IF_ERROR(read_value());
  int16_t &first = firsts_.at(component);
  first = static_cast<int16_t>(
      JpegSampleAt(distance, static_cast<uint16_t>(first)));
  if (!is_known(first)) return false;
  block[0] = first;

  for (size_t z = 1; z < kJpegBlock; ++z) {
    ASSIGN_OR_RETURN(next, in_.Next16());
    found = scan_.other_codes[component].Find(next);
    if (found.bits == 0) return false;
    in_.Skip(found.bits);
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
  return !in_.is_made_up();
}

absl::StatusOr<bool> JpegScanReader::ReadRow(JpegMcuRow &row) {
  const JpegLayout &layout = scan_.layout;
  for (uint32_t x = 0; x < layout.mcus_across; ++x, ++mcu_) {
    if (scan_.restart_interval != 0 && mcu_ != 0 &&
        mcu_ % scan_.restart_interval == 0) {
      ASSIGN_OR_RETURN(bool restarts, in_.Restart());
      if (!restarts) return false;
      firsts_ = {};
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
  if (mcu_ == layout.mcu_rows * layout.mcus_across) in_.EndByte();
  return true;
}

}  // namespace refold
