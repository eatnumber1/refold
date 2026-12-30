// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests tools/verdict against its sibling <name>.failure file. No proof tried:
// it runs the compiled binary through a symlink in a temporary directory.
#include <sys/wait.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

struct Case {
  std::string_view name;
  std::optional<std::string_view> failure;
  int exit_code;
  std::string_view expected_output;
};

class VerdictTest : public testing::TestWithParam<Case> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(VerdictTest, ReportsFailureFileAndExitCode) {
  const Case &test_case = GetParam();
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       bedrock::MakeTempDirectory(testing::TempDir(), "v"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  ASSERT_OK_AND_ASSIGN(std::string target,
                       bedrock::syscalls::realpath("tools/verdict"));
  std::string program = absl::StrCat(directory, "/check");
  ASSERT_THAT(bedrock::syscalls::symlink(target, program), IsOk());
  if (test_case.failure.has_value()) {
    ASSERT_THAT(bedrock::WriteStringToFile(absl::StrCat(program, ".failure"),
                                           *test_case.failure),
                IsOk());
  }
  std::vector<std::string> argv = {program};
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(program, argv, bedrock::Capture::kOutput));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), test_case.exit_code);
  if (test_case.failure.has_value()) {
    EXPECT_EQ(run.output, test_case.expected_output);
  } else {
    EXPECT_THAT(run.output, HasSubstr(test_case.expected_output));
  }
}

// NOLINTNEXTLINE(modernize-type-traits): the macro is so.
INSTANTIATE_TEST_SUITE_P(
    Cases, VerdictTest,
    testing::Values(
        Case{.name = "EmptyFilePasses",
             .failure = "",
             .exit_code = 0,
             .expected_output = ""},
        Case{.name = "FailureTextFails",
             .failure = "it broke",
             .exit_code = 1,
             .expected_output = "it broke\n"},
        Case{.name = "MissingFileErrors",
             .failure = std::nullopt,
             .exit_code = 2,
             .expected_output = "could not read verdict file"}),
    [](const testing::TestParamInfo<Case> &test) {
      return std::string(test.param.name);
    });

}  // namespace
}  // namespace refold
