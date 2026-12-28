// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with JPEG pictures, made again from the rest of the file and a record
// of the scans in less than they take, which refold/jpeg_writer.h writes. What
// the file is does not matter here.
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

// What the numbers of the pictures are stored with.
enum class JpegLevel : uint8_t {
  // JpegQuickModel, which takes a fifth of the time.
  kQuick,
  // JpegModel, which takes about 3% less space.
  kSmall,
};

// A chunk is made in memory, and takes the longer the more it has, so more
// bytes of the file than this are damage, or more blocks. A read may take 10 s
// (docs/performance.md): the small level takes some 9 s for a photo's 1 MiB on
// the machine there, and the quick one some 8 s for 4.
inline constexpr uint64_t kMostSmallJpegChunk = uint64_t{1} << 20;
inline constexpr uint64_t kMostQuickJpegChunk = uint64_t{1} << 22;
constexpr uint64_t MostJpegChunk(JpegLevel level) {
  return level == JpegLevel::kSmall ? kMostSmallJpegChunk : kMostQuickJpegChunk;
}
// Twice what refold gives one (JpegPackOptions).
inline constexpr uint64_t kMostJpegChunkBlocks = uint64_t{1} << 18;
// JpegMcuRow::Numbers() of its rows.
inline constexpr uint64_t kMostJpegChunkNumbers = uint64_t{1} << 22;

// What a record begins with. What the model wrote follows.
struct JpegRows {
  uint32_t first_row = 0;
  uint32_t rows = 0;
  // JpegMcuRow::Numbers() of these. How long a read takes follows from it.
  uint64_t numbers = 0;
  // Before the first row.
  JpegScanState state;
  // As the model takes it.
  uint32_t table_bits = 0;

  void AppendTo(const JpegLayout &layout, std::string &record) const;
  // nullopt if the record is damaged, or says what is too much.
  static std::optional<JpegRows> TakeFrom(JpegLevel level,
                                          const JpegLayout &layout,
                                          Decoder &record);
};

// "jpeg-pack": the file, from the rest and the record, and has no parameters.
// Version 4 is that of JpegLevel::kSmall, and 5 that of kQuick.
std::unique_ptr<const Function> JpegPackFunction();
std::unique_ptr<const Function> QuickJpegPackFunction();
// The one of these for records of `level`.
std::unique_ptr<const Function> JpegPackFunctionOf(JpegLevel level);

}  // namespace refold

#endif  // REFOLD_JPEG_PACK_H_
