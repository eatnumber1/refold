// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the numbers of a JPEG picture from its scan. Only who stores a picture
// needs it: to make one again takes refold/jpeg_scan.h alone. So what it reads
// is to be written again and compared, and it need not see all that is wrong
// with a scan.
#ifndef REFOLD_JPEG_SCAN_READER_H_
#define REFOLD_JPEG_SCAN_READER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_bits_in.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_scan.h"

namespace refold {

class JpegScanReader {
 public:
  // `scan` begins at `offset` of `file`. Both have to outlive this.
  JpegScanReader(const JpegScan &scan, const Bytes &file, uint64_t offset)
      : scan_(scan), in_(file, offset) {}

  // Reads the next row of MCUs, and there has to be one. False if the scan is
  // damaged, ends early, or has a number that is not less than kJpegLimit up or
  // down. Nothing may be read after that.
  absl::StatusOr<bool> ReadRow(JpegMcuRow &row);

  // Whether the last byte before a marker is filled with ones, as far as one
  // was read that has to be filled.
  std::optional<bool> fills_with_ones() const { return in_.fills_with_ones(); }

 private:
  absl::StatusOr<bool> ReadBlock(size_t component, JpegBlock &block);

  const JpegScan &scan_;
  uint32_t mcu_ = 0;
  std::array<int16_t, kMostJpegComponents> firsts_ = {};
  JpegBitsIn in_;
};

}  // namespace refold

#endif  // REFOLD_JPEG_SCAN_READER_H_
