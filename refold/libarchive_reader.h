// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unpacks a rar or tar archive with libarchive, which reads it from front to
// back.
#ifndef REFOLD_LIBARCHIVE_READER_H_
#define REFOLD_LIBARCHIVE_READER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "archive.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/byte_source.h"
#include "refold/clocks.h"
#include "refold/hash.h"

namespace refold {

enum class StreamFormat : uint8_t { kRar, kTar };

struct StreamEntry {
  std::string name;
  uint64_t size = 0;
  // Those of its bytes that a sparse file in a tar archive does not store.
  uint64_t hole_bytes = 0;
  bool directory = false;
  // A symbolic or a hard one.
  bool link = false;
  // One with contents, or a file without.
  bool regular = false;
  bool encrypted = false;
  bool modification_time = false;
  bool attributes = false;
};

class LibarchiveReader {
 public:
  // The files of the archive in their order, which must outlive the reader, and
  // so must `stop`.
  static absl::StatusOr<std::unique_ptr<LibarchiveReader>> Create(
      std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
      StreamFormat format, const bedrock::TerminationFlag &stop);
  // An archive in one volume, which is all that `source` has. Its errors are
  // those of the reader.
  static absl::StatusOr<std::unique_ptr<LibarchiveReader>> Create(
      ByteSource &source, StreamFormat format,
      const bedrock::TerminationFlag &stop);

  // The next member, nullopt at the end. An error of any call is kUnimplemented
  // for what libarchive cannot unpack, kDataLoss for what is damaged,
  // kCancelled soon after `stop` is set, and else that of a system call.
  absl::StatusOr<std::optional<StreamEntry>> Next();
  // The next bytes of the member; 0 at its end.
  absl::StatusOr<size_t> Read(std::span<uint8_t> out);
  // Whether the members after an error can still be read.
  bool can_go_on() const { return can_go_on_; }

  // Reads what is left of the volumes, and returns the BLAKE3 of each.
  absl::StatusOr<std::vector<std::string>> HashVolumes();
  // How many of the bytes behind the archive's end are not zero, once
  // HashVolumes has read them.
  uint64_t bytes_after_end() const { return bytes_after_end_; }
  // What the hashes took so far.
  const Clocks &hash_clocks() const { return hash_clocks_; }

 private:
  struct Volume {
    LibarchiveReader *absl_nonnull reader;
    // One of them is null.
    const bedrock::FileDescriptor *absl_nullable file = nullptr;
    ByteSource *absl_nullable source = nullptr;
    uint64_t offset = 0;
    Blake3 hash;
  };
  struct Free {
    void operator()(struct archive *absl_nonnull archive) const {
      archive_read_free(archive);
    }
  };

  explicit LibarchiveReader(const bedrock::TerminationFlag &stop);

  absl::Status Open(StreamFormat format);

  static la_ssize_t OnRead(struct archive *absl_nonnull archive,
                           void *absl_nonnull volume,
                           const void *absl_nullable *absl_nonnull buffer);
  absl::StatusOr<size_t> ReadVolume(Volume &volume);
  absl::Status Error(la_ssize_t result);

  const bedrock::TerminationFlag &stop_;
  std::vector<Volume> volumes_;
  std::vector<uint8_t> buffer_;
  // The first failed read of a file, which libarchive cannot carry.
  absl::Status status_;
  bool can_go_on_ = true;
  Clocks hash_clocks_;
  uint64_t bytes_after_end_ = 0;
  // How much of buffer_ the last read filled.
  size_t last_read_ = 0;

  std::unique_ptr<struct archive, Free> archive_;
};

}  // namespace refold

#endif  // REFOLD_LIBARCHIVE_READER_H_
