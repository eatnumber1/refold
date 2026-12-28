// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tiles of a DNG's picture, each a lossless JPEG (refold/lossless_jpeg.h),
// made again from the samples, which lie elsewhere without compression: in the
// camera's own file, or in the picture of a sensor (refold/sensor_pack.h).
#ifndef REFOLD_LOSSLESS_TILES_H_
#define REFOLD_LOSSLESS_TILES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/lossless_jpeg.h"

namespace refold {

// Where the picture lies in rows of samples, each of 2 bytes with the lower one
// first, and how it is cut into tiles, row after row of them. Those on the
// right and at the bottom may go past the picture.
struct TiledPicture {
  // Of the samples that it lies in: how many a row has, and where the picture
  // begins.
  uint64_t stride = 0;
  uint64_t left = 0;
  uint64_t top = 0;

  uint64_t width = 0;
  uint64_t rows = 0;
  uint64_t tile_width = 0;
  uint64_t tile_rows = 0;

  // No number is 0 that must not be, or so large that a product of them
  // overflows or a row of tiles does not fit in memory.
  bool IsSound() const;
  uint64_t tiles_across() const;
  uint64_t tiles_down() const;
};

struct TileCounts {
  uint64_t made = 0;
  // Those that are in the record as they were.
  uint64_t kept = 0;
};

class LosslessTilesWriter {
 public:
  // `samples` has the rows that the picture lies in, and `out` is an empty file
  // for the record. Both must outlive the writer. The picture is sound and lies
  // within the samples.
  LosslessTilesWriter(const TiledPicture &picture, const Bytes &samples,
                      const bedrock::FileDescriptor &out)
      : picture_(picture), samples_(samples), table_(out) {}

  // The next row of tiles, with whatever follows each one in the file.
  absl::Status AddRow(std::span<const std::vector<uint8_t>> tiles);
  // After all rows.
  absl::StatusOr<TileCounts> Finish();

 private:
  const TiledPicture picture_;
  const Bytes &samples_;
  ChunkTableWriter table_;
  uint64_t row_ = 0;
  TileCounts counts_;
};

// "lossless-tiles": the tiles, one after another. The inputs are the samples
// and the record. It has no parameters.
std::unique_ptr<const Function> LosslessTilesFunction();

}  // namespace refold

#endif  // REFOLD_LOSSLESS_TILES_H_
