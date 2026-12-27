// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program itself.

// include-cleaner looks for the SIG* names in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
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

TEST(Measure7zTest, ASpacingGivenTwiceCountsOnce) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({"--spacing=64KiB,65536", TestFilePath("lzma.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0);
  EXPECT_THAT(run.output, HasSubstr("| 64 KiB | LZMA | 1 | 10 |"));
}

TEST(Measure7zTest, ASummaryThatCannotBeWrittenIsAFailure) {
  std::vector<std::string> argv = {"measure_7z", TestFilePath("copy.7z")};
  std::vector<bedrock::syscalls::SpawnAction> actions = {
      bedrock::syscalls::SpawnAction::Open(STDOUT_FILENO, "/dev/full", O_WRONLY,
                                           0)};
  ASSERT_OK_AND_ASSIGN(pid_t pid, bedrock::syscalls::posix_spawn(
                                      "refold/measure_7z", actions, argv,
                                      bedrock::CallersEnvironment()));
  int wait_status = 0;
  ASSERT_THAT(bedrock::syscalls::waitpid(pid, &wait_status, 0), IsOk());
  EXPECT_EQ(WEXITSTATUS(wait_status), 1);
}

TEST(Measure7zTest, ResultsThatCannotBeWrittenEndTheRunWithItsSummary) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  // Named outside a macro's arguments: RLIMIT_FSIZE is a macro of itself.
  constexpr int kFileSize = RLIMIT_FSIZE;
  // The program inherits both: a write past the limit fails with EFBIG.
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       bedrock::syscalls::getrlimit(kFileSize));
  ASSERT_THAT(bedrock::syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  ASSERT_THAT(bedrock::syscalls::setrlimit(
                  kFileSize, {.rlim_cur = 0, .rlim_max = old_limit.rlim_max}),
              IsOk());
  absl::StatusOr<bedrock::ProgramRun> run =
      Measure7z({absl::StrCat("--json=", directory, "/out.json"),
                 TestFilePath("copy.7z"), TestFilePath("lzma.7z")});
  ASSERT_THAT(bedrock::syscalls::setrlimit(kFileSize, old_limit), IsOk());
  ASSERT_THAT(bedrock::syscalls::sigaction(SIGXFSZ, SIG_DFL), IsOk());
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 1);
  EXPECT_THAT(run->output,
              AllOf(HasSubstr("1 archives, 1 blocks measured"),
                    HasSubstr("The run was stopped before the end.")));
}

TEST(Measure7zTest, ADirectoryThatCannotBeSearchedIsCounted) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string below(200, 'd');
  ASSERT_THAT(bedrock::MakeDirectory(absl::StrCat(directory, "/", below)),
              IsOk());
  // The directory's own name just fits a path; the one below it does not.
  std::string path = directory;
  while (path.size() + 100 < PATH_MAX) path += "/.";
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Measure7z({path}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output, AllOf(HasSubstr("0 archives, 0 blocks measured"),
                                HasSubstr("## Not measured")));
}

TEST(Measure7zTest, ASignalEndsTheRunWithItsSummary) {
  // The program names each archive as it starts it. These names are far more
  // than the output's buffers hold, so it cannot end before the signal that
  // is sent when the first of them is read.
  constexpr size_t kArchives = 1000;
  std::string padding;
  while (padding.size() < 1000) padding += "./";
  std::vector<std::string> argv = {"measure_7z"};
  argv.resize(1 + kArchives, absl::StrCat(padding, TestFilePath("copy.7z")));

  sigset_t interrupt;
  sigemptyset(&interrupt);
  sigaddset(&interrupt, SIGINT);
  ASSERT_OK_AND_ASSIGN(
      sigset_t old_mask,
      bedrock::syscalls::pthread_sigmask_old(SIG_BLOCK, interrupt));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(bedrock::syscalls::pthread_sigmask(SIG_SETMASK, old_mask),
                IsOk());
  };
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor signals,
                       bedrock::syscalls::signalfd(interrupt));
  bool sent = false;
  auto send_once = [&](std::string_view) {
    if (sent) return;
    sent = true;
    EXPECT_THAT(bedrock::syscalls::kill(getpid(), SIGINT), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(
          "refold/measure_7z", argv, bedrock::Capture::kOutput,
          {.on_output = send_once, .forwarded_signals = &signals}));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("## Decoding whole blocks"),
                    HasSubstr("The run was stopped before the end."),
                    Not(HasSubstr("1000 archives"))));
}

}  // namespace
}  // namespace refold
