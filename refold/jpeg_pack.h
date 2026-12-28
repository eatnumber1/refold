// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with JPEG pictures, made again from the rest of the file and a record
// of the scans in less than they take (refold/jpeg_model.h), which
// refold/jpeg_writer.h writes. What the file is does not matter here.
#ifndef REFOLD_JPEG_PACK_H_
#define REFOLD_JPEG_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "absl/status/statusor.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_scan.h"

namespace refold {

// A chunk without a record is its contents. One with a record is some rows of
// MCUs of a scan, whose headers are its contents. Each such begins to learn
// anew.
//
// A chunk is made in memory, and takes the longer the more it has, so more than
// this is damage.
inline constexpr uint64_t kMostJpegChunk = uint64_t{1} << 22;
inline constexpr uint64_t kMostJpegChunkBlocks = uint64_t{1} << 18;

// What a record begins with. What JpegModel wrote follows.
struct JpegRows {
  uint32_t first_row = 0;
  uint32_t rows = 0;
  // Before the first row.
  JpegScanState state;
  // As JpegModel takes it.
  uint32_t table_bits = 0;

  void AppendTo(const JpegLayout &layout, std::string &record) const;
  // nullopt if the record is damaged, or says what is too much.
  static std::optional<JpegRows> TakeFrom(const JpegLayout &layout,
                                          Decoder &record);
};

// "jpeg-pack": the file, from the rest and the record. It has no parameters.
std::shared_ptr<const Function> JpegPackFunction();

}  // namespace refold

#endif  // REFOLD_JPEG_PACK_H_
