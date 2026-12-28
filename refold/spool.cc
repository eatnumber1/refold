// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/spool.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

absl::Status Write(const bedrock::FileDescriptor &file, uint64_t offset,
                   std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, data.data(), data.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    data = data.subspan(count);
  }
  return absl::OkStatus();
}

class SpooledBytes : public Bytes {
 public:
  SpooledBytes(bedrock::FileDescriptor file, uint64_t size, SourceOpener open)
      : file_(std::move(file)), size_(size), open_(std::move(open)) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    if (offset + out.size() > written_.load(std::memory_order_acquire)) {
      RETURN_IF_ERROR(DecodeUpTo(offset + out.size()));
    }
    FileSource source(file_, offset, out.size());
    return ReadUpTo(source, out).status();
  }

 private:
  absl::Status DecodeUpTo(uint64_t end) const {
    absl::MutexLock lock(mutex_);
    absl::Status status = Decode(end);
    if (status.ok() || !reads_ahead_) return status;
    // What failed may lie behind what is asked for.
    reads_ahead_ = false;
    return Decode(end);
  }

  absl::Status Decode(uint64_t end) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    if (end >= damaged_) return damage_;
    absl::FixedArray<uint8_t> buffer(
        std::min(kSpoolBuffer, static_cast<size_t>(size_)));
    while (written_.load(std::memory_order_relaxed) < end) {
      absl::Status status = DecodeSome(end, std::span<uint8_t>(buffer));
      if (!status.ok()) {
        // A decoder that failed is of no more use.
        source_ = nullptr;
        decoded_ = 0;
        // The stream does not get better, as a disk may.
        if (!reads_ahead_ && absl::IsDataLoss(status)) {
          damaged_ = end;
          damage_ = status;
        }
        return status;
      }
    }
    return absl::OkStatus();
  }

  absl::Status DecodeSome(uint64_t end, std::span<uint8_t> buffer) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    if (source_ == nullptr) {
      ASSIGN_OR_RETURN(source_, open_());
    }
    uint64_t want = (reads_ahead_ ? size_ : end) - decoded_;
    ASSIGN_OR_RETURN(size_t count,
                     source_->Read(buffer.first(static_cast<size_t>(
                         std::min<uint64_t>(want, buffer.size())))));
    if (count == 0) {
      return absl::DataLossError(absl::StrCat("A stream ends after ", decoded_,
                                              " bytes, not ", size_));
    }
    // After a failure the first bytes come once more.
    if (decoded_ + count > written_.load(std::memory_order_relaxed)) {
      RETURN_IF_ERROR(Write(file_, decoded_, buffer.first(count)));
      written_.store(decoded_ + count, std::memory_order_release);
    }
    decoded_ += count;
    // What a decoder keeps may be large.
    if (decoded_ == size_) source_ = nullptr;
    return absl::OkStatus();
  }

  bedrock::FileDescriptor file_;
  uint64_t size_;
  // How many bytes the file has. They never change.
  mutable std::atomic<uint64_t> written_ = 0;

  mutable absl::Mutex mutex_;
  mutable SourceOpener open_ ABSL_GUARDED_BY(mutex_);
  // Null before the first byte, after the last and after a failure.
  mutable std::unique_ptr<ByteSource> source_ ABSL_GUARDED_BY(mutex_);
  // How many bytes source_ gave.
  mutable uint64_t decoded_ ABSL_GUARDED_BY(mutex_) = 0;
  // Whether to decode more than is asked for.
  mutable bool reads_ahead_ ABSL_GUARDED_BY(mutex_) = true;
  // The least number of bytes that the stream was found too damaged to give,
  // and why.
  mutable uint64_t damaged_ ABSL_GUARDED_BY(mutex_) =
      std::numeric_limits<uint64_t>::max();
  mutable absl::Status damage_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace

absl::StatusOr<std::unique_ptr<const Bytes>> Spool(const std::string &directory,
                                                   uint64_t size,
                                                   SourceOpener open) {
  constexpr mode_t kOwnerOnly = 0600;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                O_RDWR | O_TMPFILE | O_CLOEXEC, kOwnerOnly));
  return std::make_unique<SpooledBytes>(std::move(file), size, std::move(open));
}

}  // namespace refold
