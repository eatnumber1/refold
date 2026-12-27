// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file as an object.
#ifndef REFOLD_FILE_BYTES_H_
#define REFOLD_FILE_BYTES_H_

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

enum class ReadFrom : uint8_t {
  kAnywhere,
  // Past the page cache, so that it is what the disk has. A file system without
  // O_DIRECT, such as some that keep files in memory, is read as kAnywhere.
  kDisk,
};

// The regular file at `path`, as long as it is now. A read of it after it was
// made shorter fails.
absl::StatusOr<std::shared_ptr<const Bytes>> OpenFile(
    bedrock::DirFd directory, std::string_view path,
    ReadFrom from = ReadFrom::kAnywhere);

// The same of a regular file that is open for reading. For kDisk it was opened
// with O_DIRECT.
absl::StatusOr<std::shared_ptr<const Bytes>> BytesOfFile(
    bedrock::FileDescriptor file, ReadFrom from = ReadFrom::kAnywhere);

// The same of a file of any type that stays the caller's, and must outlive it.
absl::StatusOr<std::unique_ptr<const Bytes>> BorrowFile(
    const bedrock::FileDescriptor &file);

// Writes all of `bytes` into the file, from `offset` on.
absl::Status WriteBytes(const bedrock::FileDescriptor &file, uint64_t offset,
                        std::span<const uint8_t> bytes);

}  // namespace refold

#endif  // REFOLD_FILE_BYTES_H_
