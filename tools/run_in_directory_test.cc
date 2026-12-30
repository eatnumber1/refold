// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps that fail, and what a program is given (run_in_directory_main.cc).
// The archives of refold/testonly are made with the others.
#include <sys/wait.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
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
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kTool[] = "tools/run_in_directory";
// Exits with 0 only if HOME is set and empty, and prints it otherwise.
constexpr char kHomeVerdict[] = "tools/home_verdict";

class RunInDirectoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The program takes paths from where it is run.
    ASSERT_OK_AND_ASSIGN(directory_,
                         bedrock::syscalls::mkdtemp("steps.XXXXXX"));
  }

  // What the program prints if it does `steps`, and in `exit_code_` its exit
  // code.
  std::string Do(const std::vector<std::vector<std::string>> &steps) {
    std::vector<std::string> arguments = {kTool, "out", directory_};
    for (const std::vector<std::string> &step : steps) {
      arguments.insert(arguments.end(), step.begin(), step.end());
      arguments.emplace_back("--");
    }
    const std::vector<std::pair<std::string, std::string>> environment = {
        {"HOME", "inherited"}};
    absl::StatusOr<bedrock::ProgramRun> run =
        bedrock::RunProgram(kTool, arguments, bedrock::Capture::kOutput,
                            {.environment = environment});
    if (!run.ok()) return run.status().ToString();
    exit_code_ = WEXITSTATUS(run->wait_status);
    return run->output;
  }

  std::string directory_;
  int exit_code_ = -1;
};

TEST_F(RunInDirectoryTest, AProgramThatFailsIsNamedWithWhatItPrints) {
  EXPECT_THAT(Do({{"env", "HOME", "it broke"}, {"run", kHomeVerdict}}),
              HasSubstr("tools/home_verdict failed: it broke"));
  EXPECT_EQ(exit_code_, 1);
}

TEST_F(RunInDirectoryTest, AProgramGetsTheVariablesOfTheStepsAlone) {
  EXPECT_THAT(Do({{"run", kHomeVerdict}}), HasSubstr("HOME is not set"));
  EXPECT_THAT(Do({{"env", "HOME", ""}, {"run", kHomeVerdict}}), IsEmpty());
  EXPECT_EQ(exit_code_, 0);
}

TEST_F(RunInDirectoryTest, ATextThatAFileLacksIsAnError) {
  const std::string file = absl::StrCat("{root}/", directory_, "/a");
  EXPECT_THAT(Do({{"write", "a", "some text"}, {"expect", file, "text"}}),
              IsEmpty());
  EXPECT_EQ(exit_code_, 0);
  EXPECT_THAT(Do({{"expect", file, "other"}}), HasSubstr("has no other"));
  EXPECT_EQ(exit_code_, 1);
}

TEST_F(RunInDirectoryTest, TheLastPartOfASplitFileIsTheRest) {
  ASSERT_THAT(bedrock::WriteStringToFile("whole", "abcde"), IsOk());
  EXPECT_THAT(Do({{"split", "part.", "whole", "2"}}), IsEmpty());
  EXPECT_THAT(bedrock::ReadFileToString(absl::StrCat(directory_, "/part.001")),
              IsOkAndHolds("cd"));
  EXPECT_THAT(bedrock::ReadFileToString(absl::StrCat(directory_, "/part.002")),
              IsOkAndHolds("e"));
}

TEST_F(RunInDirectoryTest, KeepsAFileOfTheDirectoryAsTheOutput) {
  EXPECT_THAT(Do({{"write", "a", "some text"}, {"keep", "a"}}), IsEmpty());
  EXPECT_EQ(exit_code_, 0);
  EXPECT_THAT(bedrock::ReadFileToString("out"), IsOkAndHolds("some text"));
  // As when a program did not make it, whatever it says.
  EXPECT_THAT(Do({{"keep", "b"}}), HasSubstr("NOT_FOUND"));
  EXPECT_EQ(exit_code_, 1);
}

TEST_F(RunInDirectoryTest, WhatIsNotAStepIsAnError) {
  for (const std::vector<std::string> &step :
       {std::vector<std::string>{"touch", "a"},
        {"mkdir"},
        {"split", "part.", "whole", "0"},
        {}}) {
    EXPECT_THAT(Do({step}), HasSubstr("INVALID_ARGUMENT"));
    EXPECT_EQ(exit_code_, 1);
  }
}

}  // namespace
}  // namespace refold
