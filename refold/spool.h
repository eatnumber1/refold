// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object that can only be decoded from its first byte on.
#ifndef REFOLD_SPOOL_H_
#define REFOLD_SPOOL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "absl/functional/any_invocable.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {

// How much is asked of a source at a time.
inline constexpr size_t kSpoolBuffer = size_t{1} << 16;

// Begins to decode the object. It may be called again after a failed read.
using SourceOpener =
    absl::AnyInvocable<absl::StatusOr<std::unique_ptr<ByteSource>>()>;

// The first `size` bytes of what `open` gives. They are decoded once, as far as
// they are read, into a file without a name in `directory`, which takes up to
// `size` bytes for as long as the object is kept. A read of what cannot be
// decoded fails, and what lies before that can be read.
//
// So the first read may take as long as all before it: this is the baseline of
// DESIGN.md, "Constant cost". refold/checkpoints.h makes a long stream of
// stretches that are each such an object.
absl::StatusOr<std::unique_ptr<const Bytes>> Spool(const std::string &directory,
                                                   uint64_t size,
                                                   SourceOpener open);

}  // namespace refold

#endif  // REFOLD_SPOOL_H_
