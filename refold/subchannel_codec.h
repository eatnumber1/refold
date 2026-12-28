// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The subchannel data of a CD, as a CloneCD .sub file has it, in a small part
// of its size. Any file comes back exactly, but only such a one gets small.
//
// The format, whose numbers are little-endian:
//   8 bytes   "RFSUBCH" and the version, 1
//   8 bytes   the length of the original
//   4 bytes   for each block, how long it is here, with its CRC-32
//   the blocks, each of 16,384 sectors of 96 bytes but for the last, which
//   also has what is left of the original after its last whole sector:
//     4 bytes   the CRC-32 of the original's bytes
//     the rest  LZMA data without a header or an end marker (lc 3, lp 0, pb 0,
//               a dictionary of 2 MiB), or, if that is not shorter, what it
//               would hold: then it has the same length as that
// The LZMA data holds:
//   1 byte    for each sector, its SubchannelKind: 0, 1 or 2
//   96 bytes  for each sector, its difference (exclusive or) from what
//             SubchannelPredictor makes of the sectors of the block before it
//   the rest of the original
// The blocks make a read at any place cost no more than one or two of them.
#ifndef REFOLD_SUBCHANNEL_CODEC_H_
#define REFOLD_SUBCHANNEL_CODEC_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {

// Of 16,384 sectors. All of their places are read to open the data. A CD has
// 28 of them.
inline constexpr uint64_t kMostSubchannelBlocks = uint64_t{1} << 16;

// Reads `original` to its end, which must come after `size` bytes, and writes
// the format to the empty file `out`. Returns how many bytes that took.
absl::StatusOr<uint64_t> WriteSubchannel(ByteSource &original, uint64_t size,
                                         const bedrock::FileDescriptor &out);

// Reads the original at any place. For one thread at a time.
class SubchannelReader {
 public:
  // kInvalidArgument for a file of another kind, and kUnimplemented for another
  // version.
  static absl::StatusOr<SubchannelReader> Open(const Bytes &file);

  // Of the original.
  uint64_t size() const { return size_; }

  // Fills `out` from `offset`. kOutOfRange past the end, and kDataLoss if the
  // file is damaged there.
  absl::Status Read(uint64_t offset, std::span<uint8_t> out);

 private:
  struct Block {
    uint64_t offset = 0;
    uint32_t size = 0;
  };

  SubchannelReader(const Bytes &file, uint64_t size)
      : file_(&file), size_(size) {}

  absl::Status Load(size_t block);

  const Bytes *absl_nonnull file_;
  uint64_t size_;
  std::vector<Block> blocks_;
  // The last block that was decoded.
  std::optional<size_t> loaded_;
  std::vector<uint8_t> bytes_;
};

}  // namespace refold

#endif  // REFOLD_SUBCHANNEL_CODEC_H_
