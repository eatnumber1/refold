// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with JPEG pictures that have several scans, made again from a file in
// which each has one (refold/jpeg_plain_scan.h) and a record of how they had
// several, which refold/jpeg_scans_writer.h writes. That other file takes
// little when refold/jpeg_pack.h stores it.
#ifndef REFOLD_JPEG_SCANS_H_
#define REFOLD_JPEG_SCANS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/pieces.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_part_scan.h"

namespace refold {

// A chunk without a record is its contents. One with a record is what one or
// more scans have of some rows of MCUs, whose bytes in the one scan are its
// contents, without the marker before them and the last byte.
//
// A chunk is made in memory, and takes the longer the more it has, so more than
// this is damage.
inline constexpr uint64_t kMostJpegScansChunk = uint64_t{1} << 22;
inline constexpr uint64_t kMostJpegScansBlocks = uint64_t{1} << 18;
inline constexpr size_t kMostScansInChunk = 64;

// A record begins with the number of the first row, how many there are, and
// the end of their bytes: refold/jpeg_pack.h makes that only with the next row,
// and a read would take another of its chunks. Then each scan has one of these.
struct JpegScanRecord {
  // Segments up to the one that begins the scan. The first record of a chunk
  // has all that the scan takes, and the others what is new.
  std::string headers;
  // So many of the last bytes of them are in the file, before the scan.
  uint64_t printed = 0;
  // Before the first row.
  JpegPartState state;
  JpegRuns runs;

  void AppendTo(const JpegPartScan &scan, std::string &record) const;
};

// The packed bytes of a chunk. kDataLoss if they are more than `packed_size`,
// or the record is damaged.
absl::StatusOr<std::vector<uint8_t>> MakeJpegScans(std::string contents,
                                                   std::string_view record,
                                                   uint64_t packed_size);

// What a chunk takes follows from its bytes and from these: of each scan, the
// blocks that its components have in the rows, and the numbers that it may have
// of them.
struct JpegScansWork {
  uint64_t blocks = 0;
  uint64_t numbers = 0;
};
// kDataLoss if the record is damaged.
absl::StatusOr<JpegScansWork> WorkOfJpegScans(std::string_view record);

// "jpeg-scans": the file, from the other file and the record. It has no
// parameters.
std::unique_ptr<const Function> JpegScansFunction();

}  // namespace refold

#endif  // REFOLD_JPEG_SCANS_H_
