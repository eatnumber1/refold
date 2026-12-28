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
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_scan.h"

namespace refold {

class JpegScanReader {
 public:
  // `scan` begins at `offset` of `file`. Both have to outlive this.
  JpegScanReader(const JpegScan &scan, const Bytes &file, uint64_t offset)
      : scan_(scan), file_(file), next_(offset) {}

  // Reads the next row of MCUs, and there has to be one. False if the scan is
  // damaged, ends early, or has a number that is not less than kJpegLimit up or
  // down. Nothing may be read after that.
  absl::StatusOr<bool> ReadRow(JpegMcuRow &row);

  // Whether the last byte before a marker is filled with ones, as far as one
  // was read that has to be filled.
  std::optional<bool> fills_with_ones() const { return fills_with_ones_; }

 private:
  // The next 16 bits, with zeros from the next marker or the end of the file
  // on.
  absl::StatusOr<uint32_t> Next16();
  // No more than 16, after Next16.
  void Skip(uint32_t bits) { count_ -= bits; }
  // The next byte, if there is one.
  absl::StatusOr<std::optional<uint8_t>> NextByte();
  // Takes what is left of the last byte.
  void EndByte();
  absl::StatusOr<bool> Restart();
  // How many bits follow with `code`, and those.
  absl::StatusOr<bool> ReadBlock(size_t component, JpegBlock &block);

  const JpegScan &scan_;
  const Bytes &file_;
  uint32_t mcu_ = 0;
  std::array<int16_t, kMostJpegComponents> firsts_ = {};
  std::optional<bool> fills_with_ones_;

  // The place in the file of what comes after `read_`, and in that.
  uint64_t next_;
  std::vector<uint8_t> read_;
  size_t place_ = 0;
  // The bits that are read and not taken yet, and how many of them are made up.
  uint64_t window_ = 0;
  uint32_t count_ = 0;
  uint32_t made_up_ = 0;
};

}  // namespace refold

#endif  // REFOLD_JPEG_SCAN_READER_H_
