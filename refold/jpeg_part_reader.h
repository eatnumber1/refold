// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the scans of a JPEG picture that has several. Only who stores a picture
// needs it, as refold/jpeg_scan_reader.h: what it reads is to be written again
// and compared.
#ifndef REFOLD_JPEG_PART_READER_H_
#define REFOLD_JPEG_PART_READER_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_part_scan.h"

namespace refold {

struct JpegPartRead {
  // Where the marker behind the scan is, or the end of the file.
  uint64_t end = 0;
  bool fills_with_ones = true;
  // All of them, in order.
  std::vector<JpegRun> runs;
};

// Reads the scan that begins at `offset` of `file`, and adds what it says to
// the numbers in `rows`, which are all of the picture as the scans before left
// it. nullopt if the scan is damaged or ends early, or has a number that is
// not less than kJpegLimit up or down. Then `rows` may be anything.
absl::StatusOr<std::optional<JpegPartRead>> ReadJpegPart(
    const JpegPartScan &scan, const JpegLayout &layout, bool is_progressive,
    const Bytes &file, uint64_t offset, std::vector<JpegMcuRow> &rows);

}  // namespace refold

#endif  // REFOLD_JPEG_PART_READER_H_
