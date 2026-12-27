// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The archives that the pinned 7-Zip made for the tests, and their members
// (BUILD.bazel).
#ifndef REFOLD_TESTONLY_TEST_ARCHIVES_H_
#define REFOLD_TESTONLY_TEST_ARCHIVES_H_

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"

namespace refold {

// The path of a file of this package. A test starts in its runfiles.
inline std::string TestFilePath(std::string_view name) {
  return absl::StrCat("refold/testonly/", name);
}

inline absl::StatusOr<bedrock::FileDescriptor> OpenTestFile(
    std::string_view name) {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, TestFilePath(name),
                                   O_RDONLY);
}

}  // namespace refold

#endif  // REFOLD_TESTONLY_TEST_ARCHIVES_H_
