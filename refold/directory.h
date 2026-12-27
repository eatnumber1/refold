// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_DIRECTORY_H_
#define REFOLD_DIRECTORY_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"

namespace refold {

// The names in the directory at `path`, without "." and "..".
absl::StatusOr<std::vector<std::string>> NamesIn(bedrock::DirFd parent,
                                                 std::string_view path);

}  // namespace refold

#endif  // REFOLD_DIRECTORY_H_
