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
#include "refold/stream_reader.h"

namespace refold {

// kRar is RAR 5: Rar4Reader is for those before it.
enum class StreamFormat : uint8_t { kRar, kTar };

class LibarchiveReader final : public StreamReader {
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
  // The same of one in several volumes.
  static absl::StatusOr<std::unique_ptr<LibarchiveReader>> Create(
      std::span<ByteSource *absl_nonnull const> sources, StreamFormat format,
      const bedrock::TerminationFlag &stop);

  // An error is kDataLoss for whatever libarchive cannot make sense of.
  absl::StatusOr<std::optional<StreamEntry>> Next() override;
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;
  bool can_go_on() const override { return can_go_on_; }
  absl::StatusOr<std::vector<std::string>> HashVolumes() override;
  uint64_t bytes_after_end() const override { return bytes_after_end_; }
  const Clocks &hash_clocks() const override { return hash_clocks_; }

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
