// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_bytes.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

// O_DIRECT wants the offset, the length and the memory at multiples of the
// disk's block, which is at most a page (open(2)).
constexpr size_t kPage = 4096;
constexpr size_t kPages = 64;
struct alignas(kPage) Pages {
  std::array<uint8_t, kPage * kPages> bytes;
};

absl::StatusOr<size_t> ReadSome(const bedrock::FileDescriptor &file,
                                uint64_t offset, std::span<uint8_t> out) {
  ASSIGN_OR_RETURN(size_t count,
                   bedrock::syscalls::pread(file, out.data(), out.size(),
                                            static_cast<off_t>(offset)));
  if (count == 0) {
    return absl::DataLossError(
        absl::StrCat("A file became shorter: it ends before offset ", offset));
  }
  return count;
}

class FileBytes : public Bytes {
 public:
  FileBytes(bedrock::FileDescriptor file, uint64_t size, bool direct)
      : owned_(std::move(file)), file_(owned_), size_(size), direct_(direct) {}
  // Of a file that is not its own.
  FileBytes(const bedrock::FileDescriptor *absl_nonnull file, uint64_t size)
      : file_(*file), size_(size), direct_(false) {}

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    if (direct_) return ReadDirect(offset, out);
    while (!out.empty()) {
      ASSIGN_OR_RETURN(size_t count, ReadSome(file_, offset, out));
      offset += count;
      out = out.subspan(count);
    }
    return absl::OkStatus();
  }

 private:
  absl::Status ReadDirect(uint64_t offset, std::span<uint8_t> out) const {
    auto pages = std::make_unique<Pages>();
    while (!out.empty()) {
      size_t skip = static_cast<size_t>(offset % kPage);
      size_t want = std::min(pages->bytes.size(), out.size() + skip);
      size_t whole_pages = (want + kPage - 1) / kPage * kPage;
      ASSIGN_OR_RETURN(size_t count,
                       ReadSome(file_, offset - skip,
                                std::span(pages->bytes).first(whole_pages)));
      if (count <= skip) {
        return absl::DataLossError(absl::StrCat(
            "A file became shorter: it ends before offset ", offset));
      }
      size_t taken = std::min(count - skip, out.size());
      absl::c_copy(std::span(pages->bytes).subspan(skip, taken), out.begin());
      offset += taken;
      out = out.subspan(taken);
    }
    return absl::OkStatus();
  }

  bedrock::FileDescriptor owned_;
  const bedrock::FileDescriptor &file_;
  uint64_t size_;
  bool direct_;
};

absl::StatusOr<std::unique_ptr<const Bytes>> MakeFileBytes(
    bedrock::FileDescriptor file, bool direct) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  if (!S_ISREG(stat.st_mode)) {
    return absl::InvalidArgumentError("Not a regular file");
  }
  return std::make_unique<FileBytes>(
      std::move(file), static_cast<uint64_t>(stat.st_size), direct);
}

}  // namespace

absl::StatusOr<std::unique_ptr<const Bytes>> OpenFile(bedrock::DirFd directory,
                                                      std::string_view path,
                                                      ReadFrom from) {
  // O_NONBLOCK: a FIFO is refused below, not waited for.
  constexpr int kFlags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
  bool direct = from == ReadFrom::kDisk;
  absl::StatusOr<bedrock::FileDescriptor> file = bedrock::syscalls::openat(
      directory, path, direct ? kFlags | O_DIRECT : kFlags);
  if (direct && bedrock::CarriedErrno(file.status()) == EINVAL) {
    direct = false;
    file = bedrock::syscalls::openat(directory, path, kFlags);
  }
  RETURN_IF_ERROR(file.status());
  return MakeFileBytes(*std::move(file), direct);
}

absl::StatusOr<std::unique_ptr<const Bytes>> BytesOfFile(
    bedrock::FileDescriptor file, ReadFrom from) {
  return MakeFileBytes(std::move(file), from == ReadFrom::kDisk);
}

absl::StatusOr<std::unique_ptr<const Bytes>> BorrowFile(
    const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  return std::make_unique<FileBytes>(&file,
                                     static_cast<uint64_t>(stat.st_size));
}

absl::Status WriteBytes(const bedrock::FileDescriptor &file, uint64_t offset,
                        std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, bytes.data(), bytes.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    bytes = bytes.subspan(count);
  }
  return absl::OkStatus();
}

}  // namespace refold
