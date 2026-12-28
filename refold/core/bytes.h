// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of an object, stored or derived, as the core reads them.
#ifndef REFOLD_CORE_BYTES_H_
#define REFOLD_CORE_BYTES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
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

  // A hint for whoever wants to read more at once. Some bytes are made in
  // parts: to read one byte takes as long as to read all of its part, and to
  // read two parts takes twice as long. This is where parts begin, first the
  // one that has the byte at `offset`, and where the last of them ends. They
  // are `most` at most, and follow one another. Empty if there are no parts.
  virtual absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                          size_t most) const;
};

// Whether `count` bytes from `offset` lie within `size`.
bool InRange(uint64_t size, uint64_t offset, uint64_t count);
// kOutOfRange unless they do.
absl::Status CheckRange(uint64_t size, uint64_t offset, uint64_t count);

// The `size` bytes of `whole` from `offset`. kOutOfRange if it has fewer.
// `whole` must outlive them.
absl::StatusOr<std::unique_ptr<const Bytes>> Slice(const Bytes &whole,
                                                   uint64_t offset,
                                                   uint64_t size);

// For those that still share them.
std::vector<const Bytes *absl_nonnull> Borrowed(
    std::span<const std::shared_ptr<const Bytes>> inputs);
// For those that still share what they read: `bytes`, and `inputs` as long as
// them.
std::shared_ptr<const Bytes> Keeping(
    std::unique_ptr<const Bytes> bytes,
    std::vector<std::shared_ptr<const Bytes>> inputs);
absl::StatusOr<std::shared_ptr<const Bytes>> Slice(
    std::shared_ptr<const Bytes> whole, uint64_t offset, uint64_t size);

}  // namespace refold

#endif  // REFOLD_CORE_BYTES_H_
