// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of an object, stored or derived, as the core reads them.
#ifndef REFOLD_CORE_BYTES_H_
#define REFOLD_CORE_BYTES_H_

#include <cstdint>
#include <memory>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace refold {

// A fixed number of bytes that never change and are read at any offset. The
// work of a read is bounded by a constant and the bytes asked for (DESIGN.md,
// "Constant cost"). Several threads may read at once.
class Bytes {
 public:
  Bytes() = default;
  virtual ~Bytes();
  Bytes(const Bytes &) = delete;
  Bytes &operator=(const Bytes &) = delete;

  virtual uint64_t size() const = 0;
  // Fills all of `out` with the bytes from `offset`, or fails: kOutOfRange if
  // they are not all there. After a failure `out` holds anything.
  virtual absl::Status ReadAt(uint64_t offset,
                              std::span<uint8_t> out) const = 0;
};

// Whether `count` bytes from `offset` lie within `size`.
bool InRange(uint64_t size, uint64_t offset, uint64_t count);
// kOutOfRange unless they do.
absl::Status CheckRange(uint64_t size, uint64_t offset, uint64_t count);

// The `size` bytes of `whole` from `offset`. kOutOfRange if it has fewer.
absl::StatusOr<std::shared_ptr<const Bytes>> Slice(
    std::shared_ptr<const Bytes> whole, uint64_t offset, uint64_t size);

}  // namespace refold

#endif  // REFOLD_CORE_BYTES_H_
