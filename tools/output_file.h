// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_OUTPUT_FILE_H_
#define TOOLS_OUTPUT_FILE_H_

#include <string_view>

#include "absl/status/status.h"

namespace refold {

// Makes `path` a file with only `contents`: the output of a step of the build.
absl::Status WriteOutputFile(std::string_view path, std::string_view contents);

}  // namespace refold

#endif  // TOOLS_OUTPUT_FILE_H_
