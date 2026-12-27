// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The general codec: bytes of any kind as an .xz file whose blocks can be
// decoded one by one, which xz itself can read too.
#ifndef REFOLD_XZ_BLOCKS_H_
#define REFOLD_XZ_BLOCKS_H_

#include <cstdint>
#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

// What a read of one byte decodes at most, and the memory that it takes.
inline constexpr uint64_t kXzBlockBytes = uint64_t{1} << 26;

// Writes `bytes` to the empty file `out`, and returns how many bytes that took.
// Each block is packed with several filters, and the smallest is kept.
absl::StatusOr<uint64_t> WriteXzBlocks(const Bytes &bytes,
                                       const bedrock::FileDescriptor &out);

// "unxz": what its one input, an .xz file, unpacks to. It has no parameters.
// The blocks may have any filters of the .xz format, and no block may be longer
// than kXzBlockBytes.
std::shared_ptr<const Function> UnxzFunction();

}  // namespace refold

#endif  // REFOLD_XZ_BLOCKS_H_
