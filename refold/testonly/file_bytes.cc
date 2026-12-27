// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/file_bytes.h"

#include <sys/stat.h>

#include <cstdint>
#include <memory>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

class FileBytes : public Bytes {
 public:
  FileBytes(const bedrock::FileDescriptor &file, uint64_t size)
      : file_(file), size_(size) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    FileSource source(file_, offset, out.size());
    return ReadUpTo(source, out).status();
  }

 private:
  const bedrock::FileDescriptor &file_;
  uint64_t size_;
};

}  // namespace

absl::StatusOr<std::shared_ptr<const Bytes>> BytesOf(
    const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  return std::make_shared<FileBytes>(file, static_cast<uint64_t>(stat.st_size));
}

}  // namespace refold
