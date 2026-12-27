// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The camera's own file, which Adobe's programs can put into a DNG
// (OriginalRawFileData in the DNG specification): in blocks of 65,536 bytes
// that are packed with zlib, each by itself.
#ifndef REFOLD_DNG_ORIGINAL_H_
#define REFOLD_DNG_ORIGINAL_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

struct DngOriginal {
  // Where the field's value has the packed bytes of each block that
  // refold/deflate_pack.h makes again: without the 2 bytes that zlib has before
  // them, and the 4 after them.
  struct Block {
    uint64_t offset = 0;
    uint64_t size = 0;
  };
  std::vector<Block> blocks;
  uint64_t size = 0;
};

// How many bytes the file has that `value`, that of the field, says it has
// inside. nullopt if there is none.
absl::StatusOr<std::optional<uint64_t>> SizeOfDngOriginal(const Bytes &value);

// Unpacks the file into `contents`, and writes what it takes to pack it again
// into `record`. Both are empty files. nullopt if not all of it can be
// unpacked.
absl::StatusOr<std::optional<DngOriginal>> UnpackDngOriginal(
    const std::shared_ptr<const Bytes> &value,
    const bedrock::FileDescriptor &contents,
    const bedrock::FileDescriptor &record);

}  // namespace refold

#endif  // REFOLD_DNG_ORIGINAL_H_
