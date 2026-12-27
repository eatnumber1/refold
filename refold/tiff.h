// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the directories of a TIFF file, which most cameras' raw files are too:
// where the file has its pictures, and how they are written. It changes and
// decodes nothing.
#ifndef REFOLD_TIFF_H_
#define REFOLD_TIFF_H_

#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// Before all directories and pictures.
inline constexpr uint64_t kTiffHeaderBytes = 8;

// A field and where its values lie.
struct TiffField {
  uint16_t tag = 0;
  uint16_t type = 0;
  uint64_t count = 0;
  uint64_t offset = 0;
  // Of all the values, in bytes. They lie within the file.
  uint64_t size = 0;
};

struct TiffDirectory {
  std::vector<TiffField> fields;

  // nullptr if there is none.
  const TiffField *Find(uint16_t tag) const;
};

struct Tiff {
  bool is_big_endian = false;
  // Those that follow each other from the header, and those inside them, in the
  // order in which they are found.
  std::vector<TiffDirectory> directories;
};

// Reads what there is to read: a field whose values are not in the file, and a
// directory that is not, are left out. kInvalidArgument if the file does not
// begin as a TIFF does.
absl::StatusOr<Tiff> ReadTiff(const Bytes &file);

// The values of a field of whole numbers, of 1, 2 or 4 bytes. kInvalidArgument
// if it is of others, or has more than `most`.
absl::StatusOr<std::vector<uint64_t>> TiffNumbers(const Bytes &file,
                                                  const Tiff &tiff,
                                                  const TiffField &field,
                                                  uint64_t most);

// The tags that are asked for. Some are of DNG, and not of TIFF.
inline constexpr uint16_t kTiffWidth = 256;
inline constexpr uint16_t kTiffRows = 257;
inline constexpr uint16_t kTiffBits = 258;
inline constexpr uint16_t kTiffCompression = 259;
inline constexpr uint16_t kTiffPhotometric = 262;
inline constexpr uint16_t kTiffStripOffsets = 273;
inline constexpr uint16_t kTiffSamplesPerPixel = 277;
inline constexpr uint16_t kTiffStripSizes = 279;
inline constexpr uint16_t kTiffTileWidth = 322;
inline constexpr uint16_t kTiffTileRows = 323;
inline constexpr uint16_t kTiffTileOffsets = 324;
inline constexpr uint16_t kTiffTileSizes = 325;
inline constexpr uint16_t kTiffSubDirectories = 330;
inline constexpr uint16_t kTiffOriginalFile = 50828;

// What kTiffPhotometric says of the samples of a sensor behind a mosaic of
// colour filters, and kTiffCompression of what is not compressed and of a JPEG.
inline constexpr uint64_t kTiffMosaic = 32803;
inline constexpr uint64_t kTiffUncompressed = 1;
inline constexpr uint64_t kTiffJpeg = 7;

}  // namespace refold

#endif  // REFOLD_TIFF_H_
