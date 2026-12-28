// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/scratch_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"

namespace refold {
namespace {

absl::StatusOr<bedrock::FileDescriptor> OpenNameless(
    const std::string &directory) {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                   O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
}

}  // namespace

absl::StatusOr<std::unique_ptr<ScratchFile>> ScratchFile::Make(
    std::string directory) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenNameless(directory));
  // The constructor is private.
  return std::unique_ptr<ScratchFile>(
      new ScratchFile(std::move(directory), std::move(file)));
}

absl::StatusOr<const Bytes *absl_nonnull> ScratchFile::Add(
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor made, OpenNameless(directory_));
  RETURN_IF_ERROR(write(made));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(made));
  // The writer may have needed a file of its own, and others may have been made
  // meanwhile, so it is copied.
  return AddCopy(*bytes);
}

absl::StatusOr<const Bytes *absl_nonnull> ScratchFile::AddCopy(
    const Bytes &bytes) {
  constexpr uint64_t kStep = uint64_t{1} << 20;
  uint64_t begin = size_;
  std::vector<uint8_t> room;
  for (uint64_t offset = 0; offset < bytes.size(); offset += room.size()) {
    room.resize(std::min(kStep, bytes.size() - offset));
    RETURN_IF_ERROR(bytes.ReadAt(offset, room));
    std::span<const uint8_t> left = room;
    while (!left.empty()) {
      ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                         file_, left.data(), left.size(),
                                         static_cast<off_t>(size_)));
      size_ += count;
      left = left.subspan(count);
    }
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> whole, BorrowFile(file_));
  return added_.AddSlice(added_.Add(std::move(whole)), begin, bytes.size());
}

}  // namespace refold
