// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/directory.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/dirents.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

absl::StatusOr<std::vector<std::string>> NamesIn(bedrock::DirFd parent,
                                                 std::string_view path) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor directory,
                   bedrock::syscalls::openat(
                       parent, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  return NamesIn(directory);
}

absl::StatusOr<std::vector<std::string>> NamesIn(
    const bedrock::FileDescriptor &directory) {
  constexpr size_t kBlock = size_t{1} << 16;
  std::vector<std::string> names;
  std::vector<char> records(kBlock);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t size,
                     bedrock::syscalls::getdents64(directory, records.data(),
                                                   records.size()));
    if (size == 0) return names;
    RETURN_IF_ERROR(bedrock::ForEachDirent(
        std::span<const char>(records).first(static_cast<size_t>(size)),
        [&](uint64_t /*ino*/, std::string_view name) {
          names.emplace_back(name);
        }));
  }
}

}  // namespace refold
