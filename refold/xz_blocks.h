// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The general codec: bytes of any kind as an .xz file whose blocks can be
// decoded one by one, which xz itself can read too.
#ifndef REFOLD_XZ_BLOCKS_H_
#define REFOLD_XZ_BLOCKS_H_

#include <cstdint>
#include <memory>
#include <span>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

// What a read of one byte decodes at most, and the memory that it takes.
inline constexpr uint64_t kXzBlockBytes = uint64_t{1} << 26;

// How many blocks a file has at most: its index is read as a whole.
inline constexpr uint64_t kMostXzBlocks = uint64_t{1} << 20;

// Writes `bytes` to the empty file `out`, and returns how many bytes that took.
// Each block is packed in the best of several ways: a long one in the way that
// is the best for a sample of it. A block ends after each of the `groups`,
// which are sizes that add up to that of `bytes`, and in a longer one after
// every kXzBlockBytes.
absl::StatusOr<uint64_t> WriteXzBlocks(Computing &computing, const Bytes &bytes,
                                       std::span<const uint64_t> groups,
                                       const bedrock::FileDescriptor &out);

// "unxz": what its one input, an .xz file, unpacks to. It has no parameters.
// The blocks may have any filters of the .xz format, and no block may be longer
// than kXzBlockBytes. A file with more blocks than kMostXzBlocks is refused.
std::unique_ptr<const Function> UnxzFunction();

}  // namespace refold

#endif  // REFOLD_XZ_BLOCKS_H_
