// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/scratch.h"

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

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/file_bytes.h"

namespace refold {
namespace {

absl::StatusOr<bedrock::FileDescriptor> OpenNameless(
    const std::string &directory) {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                   O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
}

// Bytes of the file of a Scratch, which they keep open.
class ScratchBytes : public Bytes {
 public:
  ScratchBytes(std::shared_ptr<const Scratch> scratch,
               std::unique_ptr<const Bytes> file)
      : scratch_(std::move(scratch)), file_(std::move(file)) {}

  uint64_t size() const override { return file_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return file_->ReadAt(offset, out);
  }

 private:
  std::shared_ptr<const Scratch> scratch_;
  std::unique_ptr<const Bytes> file_;
};

}  // namespace

absl::StatusOr<std::shared_ptr<Scratch>> Scratch::Make(std::string directory,
                                                       uint64_t most_unpacked,
                                                       PackedObjects *packed,
                                                       Mode mode) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenNameless(directory));
  // The constructor is private.
  return std::shared_ptr<Scratch>(new Scratch(
      std::move(directory), most_unpacked, packed, mode, std::move(file)));
}

absl::StatusOr<std::shared_ptr<const Bytes>> Scratch::MakeFile(
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor made, OpenNameless(directory_));
  RETURN_IF_ERROR(write(made));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(made));

  // The writer may have needed a file of its own, and others may have been made
  // meanwhile, so it is copied.
  constexpr uint64_t kStep = uint64_t{1} << 20;
  uint64_t begin = size_;
  std::vector<uint8_t> room;
  for (uint64_t offset = 0; offset < bytes->size(); offset += room.size()) {
    room.resize(std::min(kStep, bytes->size() - offset));
    RETURN_IF_ERROR(bytes->ReadAt(offset, room));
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
  return Slice(
      std::make_shared<ScratchBytes>(shared_from_this(), std::move(whole)),
      begin, bytes->size());
}

bool Scratch::TakeUnpacked(uint64_t bytes) {
  if (bytes > unpacked_left_) return false;
  unpacked_left_ -= bytes;
  return true;
}

}  // namespace refold
