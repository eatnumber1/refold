// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which programs ask for the machine's dynamic loader, and so for its C library
// (README.md, "What the build takes from the machine").
#include <elf.h>

#include <array>
#include <bit>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;

// The T at `at` of `file`.
template <typename T>
T ReadAt(std::string_view file, size_t at) {
  std::array<char, sizeof(T)> bytes = {};
  EXPECT_LE(at + bytes.size(), file.size());
  file.substr(at).copy(bytes.data(), bytes.size());
  return std::bit_cast<T>(bytes);
}

absl::StatusOr<bool> HasInterpreter(std::string_view path) {
  ASSIGN_OR_RETURN(std::string file, bedrock::ReadFileToString(path));
  EXPECT_TRUE(file.starts_with(ELFMAG)) << path;
  auto header = ReadAt<Elf64_Ehdr>(file, 0);
  EXPECT_GT(header.e_phnum, 0);
  for (size_t i = 0; i < header.e_phnum; ++i) {
    auto segment =
        ReadAt<Elf64_Phdr>(file, header.e_phoff + i * header.e_phentsize);
    if (segment.p_type == PT_INTERP) return true;
  }
  return false;
}

TEST(InterpreterTest, WhatATestRunsHasNone) {
  EXPECT_THAT(HasInterpreter("tools/verdict"), IsOkAndHolds(false));
  EXPECT_THAT(HasInterpreter("refold/refold_for_tests"), IsOkAndHolds(false));
}

TEST(InterpreterTest, WhatTheBuildRunsHasNone) {
  EXPECT_THAT(HasInterpreter("tools/run_in_directory_of_the_build"),
              IsOkAndHolds(false));
}

// A static one crashes in getpwuid_r where /etc/nsswitch.conf names a library.
TEST(InterpreterTest, TheProgramThatPeopleRunHasOne) {
  EXPECT_THAT(HasInterpreter("refold/refold"), IsOkAndHolds(true));
}

}  // namespace
}  // namespace refold
