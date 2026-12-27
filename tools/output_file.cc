// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/output_file.h"

#include <fcntl.h>

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

absl::Status WriteOutputFile(std::string_view path, std::string_view contents) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  while (!contents.empty()) {
    ASSIGN_OR_RETURN(
        size_t written,
        bedrock::syscalls::write(file, contents.data(), contents.size()));
    contents.remove_prefix(written);
  }
  return absl::OkStatus();
}

}  // namespace refold
