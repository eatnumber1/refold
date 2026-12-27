// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program itself.

#include <sys/wait.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

absl::StatusOr<bedrock::ProgramRun> Measure7z(
    std::initializer_list<std::string> arguments,
    bedrock::Capture capture = bedrock::Capture::kStdout) {
  std::vector<std::string> argv = {"measure_7z"};
  argv.insert(argv.end(), arguments);
  return bedrock::RunProgram("refold/measure_7z", argv, capture);
}

TEST(Measure7zTest, SummarizesTheArchivesItIsGiven) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string json = absl::StrCat(directory, "/out.json");
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({"--spacing=64KiB,1MiB", absl::StrCat("--json=", json),
                 TestFilePath("lzma.7z"), TestFilePath("separate.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0);
  EXPECT_THAT(run.output, AllOf(HasSubstr("2 archives, 3 blocks measured"),
                                HasSubstr("| 64 KiB | LZMA | 1 | 10 |"),
                                HasSubstr("| 1 MiB | 3 | 100.00% | 100.00% |"),
                                Not(HasSubstr("separate"))));
  EXPECT_THAT(bedrock::ReadFileToString(json),
              ::absl_testing::IsOkAndHolds(
                  AllOf(HasSubstr("lzma.7z\",\"block\":0,"),
                        HasSubstr("separate.7z\",\"block\":1,"))));

  // The results of the first run are not overwritten by another.
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun again,
      Measure7z({absl::StrCat("--json=", json), TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(again.wait_status), 2);
}

TEST(Measure7zTest, GoesOnAfterAnArchiveItCannotMeasure) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({"/nowhere.7z", TestFilePath("text.txt"),
                 TestFilePath("bzip2.7z"), TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output, AllOf(HasSubstr("4 archives, 1 blocks measured"),
                                HasSubstr("| NOT_FOUND | 1 |"),
                                HasSubstr("| INVALID_ARGUMENT | 1 |"),
                                HasSubstr("| UNIMPLEMENTED (BZip2) | 1 |")));
}

TEST(Measure7zTest, RefusesACommandLineThatAsksForNothing) {
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun no_archive,
                       Measure7z({}, bedrock::Capture::kOutput));
  EXPECT_EQ(WEXITSTATUS(no_archive.wait_status), 2);
  EXPECT_THAT(no_archive.output, HasSubstr("no archive"));
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun bad_spacing,
                       Measure7z({"--spacing=0", TestFilePath("copy.7z")},
                                 bedrock::Capture::kOutput));
  EXPECT_EQ(WEXITSTATUS(bad_spacing.wait_status), 2);
  EXPECT_THAT(bad_spacing.output, HasSubstr("not a size"));
}

}  // namespace
}  // namespace refold
