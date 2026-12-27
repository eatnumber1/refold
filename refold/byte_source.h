// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stream of bytes that is pulled from front to back: a stretch of a file, or
// what a decoder makes of other streams.
#ifndef REFOLD_BYTE_SOURCE_H_
#define REFOLD_BYTE_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

class ByteSource {
 public:
  ByteSource() = default;
  virtual ~ByteSource();
  ByteSource(const ByteSource &) = delete;
  ByteSource &operator=(const ByteSource &) = delete;

  // Fills the front of `out` and returns how many bytes it wrote: fewer than
  // asked at any time, and 0 only at the end (or for an empty `out`).
  virtual absl::StatusOr<size_t> Read(std::span<uint8_t> out) = 0;
};

// Reads until `out` is full or the source ends, and returns the bytes read.
absl::StatusOr<size_t> ReadUpTo(ByteSource &source, std::span<uint8_t> out);

// The `size` bytes of `file` from `offset`. A file that ends before them is
// an error of the read that finds it. `file` must outlive the source.
class FileSource : public ByteSource {
 public:
  FileSource(const bedrock::FileDescriptor &file, uint64_t offset,
             uint64_t size)
      : file_(file), offset_(offset), left_(size) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;

 private:
  const bedrock::FileDescriptor &file_;
  uint64_t offset_;
  uint64_t left_;
};

// `bytes`, which must outlive the source, from `offset` to their end or for
// `size` bytes if that is less.
class BytesSource : public ByteSource {
 public:
  explicit BytesSource(const Bytes &bytes, uint64_t offset = 0,
                       uint64_t size = std::numeric_limits<uint64_t>::max());

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;

 private:
  const Bytes &bytes_;
  uint64_t offset_;
  uint64_t left_;
};

}  // namespace refold

#endif  // REFOLD_BYTE_SOURCE_H_
