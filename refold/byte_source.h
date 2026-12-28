// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stream of bytes that is pulled from front to back: a stretch of a file, or
// what a decoder makes of other streams.
#ifndef REFOLD_BYTE_SOURCE_H_
#define REFOLD_BYTE_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"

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

  // For checkpoints (refold/checkpoints.h). A source that has none, which is
  // what these do unless they are overridden, answers kUnimplemented.
  //
  // Appends to `state` all that a source needs to go on from here, but for what
  // it reads again of what it made before. From here on that is noted. The
  // reader has not used the last `unread` bytes that it got. A source that will
  // give them again sets it to 0.
  virtual absl::Status Save(std::string &state, size_t &unread);
  // Appends to `needed` those of the bytes made before the last Save that were
  // read again since.
  virtual absl::Status SaveNeeded(std::string &needed);
  // Goes on from where the state was saved, on a source that was just opened as
  // that one was. It can be read no further than that one was before
  // SaveNeeded. What is damaged gives an error or wrong bytes.
  virtual absl::Status Restore(Decoder &state, Decoder &needed);

  // Some decoders forget all that they learned now and then. A state that is
  // saved just after that takes few bytes, and elsewhere it may take many.
  enum class Forgets : uint8_t { kNever, kLater, kJustNow };
  virtual Forgets forgets() const { return Forgets::kNever; }
};

// For a source that reads from `input`, of which it has `unread` in a buffer:
// saves both. RestoreInput returns what is to be in the buffer.
absl::Status SaveInput(ByteSource &input, std::span<const uint8_t> unread,
                       std::string &state);
absl::StatusOr<std::string_view> RestoreInput(ByteSource &input, Decoder &state,
                                              Decoder &needed);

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
  absl::Status Save(std::string &state, size_t &unread) override;
  absl::Status SaveNeeded(std::string &needed) override;
  absl::Status Restore(Decoder &state, Decoder &needed) override;

 private:
  const Bytes &bytes_;
  uint64_t begin_;
  uint64_t offset_;
  uint64_t left_;
};

}  // namespace refold

#endif  // REFOLD_BYTE_SOURCE_H_
