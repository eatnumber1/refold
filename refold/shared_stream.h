// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lets several decoders read one stretch of a file at about the same pace, so
// that the file itself is read once.
#ifndef REFOLD_SHARED_STREAM_H_
#define REFOLD_SHARED_STREAM_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/hash.h"

namespace refold {

// Not thread-safe. It keeps the bytes from the slowest reader's place on, and
// those that UpdateHash has not seen.
class SharedStream {
 public:
  // The `size` bytes of `file` from `offset`, read `chunk` bytes at a time.
  // `file` must outlive the stream, and the stream its readers.
  SharedStream(const bedrock::FileDescriptor &file, uint64_t offset,
               uint64_t size, size_t chunk);

  // A reader of the whole stretch. All are made before the first read.
  std::unique_ptr<ByteSource> NewReader();
  size_t readers() const { return positions_.size(); }

  // How many bytes reader `index`, counted from 0 in the order they were
  // made, can still get without a read of the file.
  uint64_t Waiting(size_t index) const { return end_ - positions_[index]; }
  // Whether all of the stretch has been read from the file.
  bool IsAllRead() const { return end_ == size_; }

  // Hashes what has been read. It is apart from Read so that a caller that
  // times its decoders does not time this. To be called often.
  void UpdateHash();
  // Reads what no reader has asked for, and returns the hash of the stretch.
  absl::StatusOr<std::string> HashWhole();

 private:
  class Reader;

  absl::Status ReadChunk();
  void DropChunks();

  FileSource source_;
  uint64_t size_;
  size_t chunk_;
  // The chunks hold the bytes [begin_, end_) of the stretch, all but the last
  // chunk_ long.
  std::deque<std::vector<uint8_t>> chunks_;
  uint64_t begin_ = 0;
  uint64_t end_ = 0;
  // Each reader's place; the end of the stretch for one that is gone.
  std::vector<uint64_t> positions_;
  uint64_t hashed_ = 0;
  Blake3 hash_;
};

}  // namespace refold

#endif  // REFOLD_SHARED_STREAM_H_
