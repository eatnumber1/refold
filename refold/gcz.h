// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// GCZ, the compressed disc image of the Dolphin emulator: a header, a table of
// blocks, and each block of the image packed by zlib by itself. The image comes
// out of it, and the file is made again of the image and a small record.
//
// A GCZ is, with little-endian numbers:
//   4 bytes  0xB10BC001, and 4 for the kind of disc
//   8 bytes  how long the packed blocks are together, and 8 for the image
//   4 bytes  how long a block of the image is, and 4 for how many there are
//   8 bytes  for each block, where it begins after the tables. The highest bit
//            says that it is stored as it is
//   4 bytes  for each block, the Adler-32 of its packed bytes
//   the packed blocks
#ifndef REFOLD_GCZ_H_
#define REFOLD_GCZ_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

inline constexpr size_t kGczHeaderBytes = 32;
// Whether a file that begins with `front` says that it is a GCZ.
bool IsGcz(std::span<const uint8_t> front);

// The image in `file`. A block that does not unpack is zeros, so that the image
// of a damaged file is one too. kInvalidArgument for what is no GCZ, or has a
// table that no program writes, and for one that is cut short.
absl::StatusOr<std::shared_ptr<const Bytes>> OpenGczImage(
    std::shared_ptr<const Bytes> file);

struct SplitGczFile {
  // The header, the level of zlib that makes the blocks, and for each block how
  // long it is and its checksum.
  std::string record;
  // The packed bytes of the blocks that zlib does not make again, and what is
  // after the last block. Null if there are none.
  std::shared_ptr<const Bytes> absl_nullable rest;
  uint64_t blocks = 0;
  uint64_t rest_blocks = 0;
};

// Reads `file` twice and packs each block of `image`, what OpenGczImage gave
// for it, once. The errors are those of OpenGczImage.
absl::StatusOr<SplitGczFile> SplitGcz(const std::shared_ptr<const Bytes> &file,
                                      const Bytes &image);

// "gcz": the file. The inputs are the image, the record and, if there is one,
// the rest; it has no parameters. A read packs the blocks that it touches.
std::shared_ptr<const Function> GczFunction();
// More than a Blu-ray disc in blocks of 16 KiB. The table is read as a whole,
// and is 48 MiB.
inline constexpr uint32_t kMostGczBlocks = uint32_t{1} << 22;

}  // namespace refold

#endif  // REFOLD_GCZ_H_
