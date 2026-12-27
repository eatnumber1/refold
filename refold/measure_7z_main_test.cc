// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program itself.

// include-cleaner looks for the SIG* names in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

// A test may write nowhere else.
std::string SpoolFlag() {
  return absl::StrCat("--spool_dir=", ::testing::TempDir());
}

absl::StatusOr<bedrock::ProgramRun> Measure7z(
    std::initializer_list<std::string> arguments,
    bedrock::Capture capture = bedrock::Capture::kStdout) {
  std::vector<std::string> argv = {"measure_7z", SpoolFlag()};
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
              ::absl_testing::IsOkAndHolds(AllOf(
                  ::testing::ContainsRegex("lzma.7z\"[^{]*\"block\":0,"),
                  ::testing::ContainsRegex("separate.7z\"[^{]*\"block\":1,"))));

  // The same records give the same summary, with no archive.
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun again,
      Measure7z({"--spacing=64KiB,1MiB", absl::StrCat("--json=", json)}));
  EXPECT_EQ(WEXITSTATUS(again.wait_status), 0);
  EXPECT_EQ(again.output, run.output);
  // They are not mixed with those of other spacings.
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun other,
      Measure7z({absl::StrCat("--json=", json), TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(other.wait_status), 2);
}

TEST(Measure7zTest, TakesZipArchivesToo) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({TestFilePath("deflate64.zip"), TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0);
  EXPECT_THAT(run.output, AllOf(HasSubstr("2 archives, 2 blocks measured"),
                                HasSubstr("## Zip archives")));
}

TEST(Measure7zTest, AnotherRunMeasuresOnlyWhatIsNotFinished) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  std::string copy = absl::StrCat(directory, "/separate.7z");
  ASSERT_OK_AND_ASSIGN(std::string bytes,
                       bedrock::ReadFileToString(TestFilePath("separate.7z")));
  ASSERT_THAT(bedrock::WriteStringToFile(copy, bytes), IsOk());
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun first,
                       Measure7z({json, copy, TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(first.wait_status), 0);
  // The lines: the header, the two blocks and the archive's own, the other's
  // two. Without the last three, one block and the other archive are left.
  std::string path = absl::StrCat(directory, "/out.json");
  ASSERT_OK_AND_ASSIGN(std::string records, bedrock::ReadFileToString(path));
  std::vector<std::string> lines = absl::StrSplit(records, '\n');
  ASSERT_EQ(lines.size(), 7);
  std::string kept = absl::StrCat(lines[0], "\n", lines[1], "\n");
  ASSERT_THAT(bedrock::WriteStringToFile(path, kept), IsOk());
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun second,
                       Measure7z({json, copy, TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(second.wait_status), 0);
  EXPECT_THAT(second.output, HasSubstr("2 archives, 3 blocks measured"));
  ASSERT_OK_AND_ASSIGN(records, bedrock::ReadFileToString(path));
  EXPECT_THAT(records, ::testing::StartsWith(kept));
  lines = absl::StrSplit(records, '\n');
  EXPECT_EQ(lines.size(), 7);
  EXPECT_THAT(lines[2], HasSubstr("\"block\":1,"));
  // With everything finished, nothing is added.
  ASSERT_THAT(Measure7z({json, copy, TestFilePath("copy.7z")}), IsOk());
  EXPECT_THAT(bedrock::ReadFileToString(path),
              ::absl_testing::IsOkAndHolds(records));
}

TEST(Measure7zTest, TakesPathsFromAFileAndMeasuresSeveralAtOnce) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  ASSERT_OK_AND_ASSIGN(std::string bytes,
                       bedrock::ReadFileToString(TestFilePath("copy.7z")));
  // Names with a new line, and with a byte that is not UTF-8.
  std::string line_break = absl::StrCat(directory, "/a\nb.7z");
  std::string not_text = absl::StrCat(directory, "/\xFF.7z");
  std::string not_text_either = absl::StrCat(directory, "/\xFE.7z");
  std::string gone = absl::StrCat(directory, "/gone\xFF.7z");
  for (const std::string &path : {line_break, not_text, not_text_either}) {
    ASSERT_THAT(bedrock::WriteStringToFile(path, bytes), IsOk());
  }
  std::string list = absl::StrCat(directory, "/list");
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  ASSERT_THAT(bedrock::WriteStringToFile(
                  list, absl::StrJoin({line_break, not_text, not_text_either,
                                       gone, TestFilePath("lzma.7z")},
                                      std::string_view("\0", 1))),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({absl::StrCat("--paths_from=", list), "--jobs=3", json,
                 "--memory=40MiB", TestFilePath("ppmd.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output, AllOf(HasSubstr("6 archives, 5 blocks measured"),
                                HasSubstr("| input or output | 1 | 0 |"),
                                Not(HasSubstr("gone"))));
  // The records can tell the two names that are not text apart. In JSON the
  // backslash of the escape is doubled.
  EXPECT_THAT(bedrock::ReadFileToString(absl::StrCat(directory, "/out.json")),
              ::absl_testing::IsOkAndHolds(AllOf(HasSubstr(R"(/\\xff.7z")"),
                                                 HasSubstr(R"(/\\xfe.7z")"))));
}

TEST(Measure7zTest, MeasuresSetsOfVolumes) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string list = absl::StrCat(directory, "/sets");
  constexpr std::string_view kNul("\0", 1);
  std::string sets;
  for (int part : {2, 1, 3, 4}) {
    absl::StrAppend(
        &sets,
        TestFilePath(absl::StrCat(
            "test_read_format_rar5_multiarchive_solid.part0", part, ".rar")),
        kNul);
  }
  absl::StrAppend(&sets, kNul, TestFilePath("copy.7z"), kNul, kNul);
  ASSERT_THAT(bedrock::WriteStringToFile(list, sets), IsOk());
  std::string from = absl::StrCat("--sets_from=", list);
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun first, Measure7z({from, json}));
  EXPECT_EQ(WEXITSTATUS(first.wait_status), 0);
  EXPECT_THAT(first.output,
              AllOf(HasSubstr("2 archives, 2 blocks measured"),
                    HasSubstr("| volumes of all archives | 4 |")));
  // It is known again, and not read.
  ASSERT_OK_AND_ASSIGN(int64_t size,
                       bedrock::FileSize(absl::StrCat(directory, "/out.json")));
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun again, Measure7z({from, json}));
  EXPECT_EQ(again.output, first.output);
  EXPECT_THAT(bedrock::FileSize(absl::StrCat(directory, "/out.json")),
              ::absl_testing::IsOkAndHolds(size));

  // A list of paths alone would be one archive.
  sets.pop_back();
  ASSERT_THAT(bedrock::WriteStringToFile(list, sets), IsOk());
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun wrong, Measure7z({from}));
  EXPECT_EQ(WEXITSTATUS(wrong.wait_status), 2);
}

TEST(Measure7zTest, KnowsTheVolumesOfASetWhereverItFindsThem) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string volumes = absl::StrCat(directory, "/volumes");
  ASSERT_THAT(bedrock::MakeDirectory(volumes), IsOk());
  // As RAR 2 has them, which rar 6.20 does not write: only their names tell
  // their order.
  FakeRar rar = {.format = 4,
                 .members = {{.name = "a",
                              .contents = std::string(2'500, 'a'),
                              .version = 20}},
                 .numbered = false};
  std::vector<std::string> files = rar.Volumes(1'000);
  ASSERT_EQ(files.size(), 3);
  std::string sets;
  auto add = [&](std::string_view name, std::string_view bytes) {
    std::string path = absl::StrCat(volumes, "/", name);
    absl::StrAppend(&sets, path, std::string_view("\0", 1));
    return bedrock::WriteStringToFile(path, bytes);
  };
  ASSERT_THAT(add("a.r01", files[2]), IsOk());
  ASSERT_THAT(add("a.rar", files[0]), IsOk());
  ASSERT_THAT(add("a.r00", files[1]), IsOk());
  sets.push_back('\0');
  std::string list = absl::StrCat(directory, "/sets");
  ASSERT_THAT(bedrock::WriteStringToFile(list, sets), IsOk());
  std::string from = absl::StrCat("--sets_from=", list);
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  // The directory has them too.
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun first,
                       Measure7z({from, json, volumes}));
  EXPECT_THAT(first.output, HasSubstr("1 archives, 1 blocks measured"));
  EXPECT_EQ(WEXITSTATUS(first.wait_status), 0);
  // The first volume's own record does not take the place of the set's.
  ASSERT_THAT(Measure7z({json, volumes}), IsOk());
  auto records = [&] {
    return bedrock::FileSize(absl::StrCat(directory, "/out.json"));
  };
  ASSERT_OK_AND_ASSIGN(off_t before, records());
  ASSERT_THAT(Measure7z({from, json}), IsOk());
  EXPECT_THAT(records(), ::absl_testing::IsOkAndHolds(before));
  // Another time of any volume makes it another set.
  ASSERT_EQ(::utimensat(AT_FDCWD, absl::StrCat(volumes, "/a.r01").c_str(),
                        std::array<struct timespec, 2>{
                            {{.tv_sec = 4'000'000'000, .tv_nsec = 0},
                             {.tv_sec = 4'000'000'000, .tv_nsec = 0}}}
                            .data(),
                        0),
            0);
  ASSERT_THAT(Measure7z({from, json}), IsOk());
  ASSERT_OK_AND_ASSIGN(off_t after, records());
  EXPECT_GT(after, before);
}

TEST(Measure7zTest, OrdersVolumesByTheNumbersInTheirNames) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  // Each volume has other contents, so that no two can change places.
  std::string contents;
  for (int i = 0; i < 11'000; ++i) {
    contents.push_back(static_cast<char>('a' + i / 1'000));
  }
  // As RAR 2 has them, which rar 6.20 does not write.
  FakeRar rar = {
      .format = 4,
      .members = {{.name = "a", .contents = contents, .version = 20}},
      .numbered = false};
  std::vector<std::string> files = rar.Volumes(1'000);
  ASSERT_EQ(files.size(), 11);
  constexpr std::string_view kNul("\0", 1);
  std::string sets;
  std::string first_path;
  for (size_t i = files.size(); i > 0; --i) {
    // On two disks, of which the first has the later volumes.
    std::string disk = absl::StrCat(directory, i % 2 == 0 ? "/1" : "/2");
    if (i > files.size() - 2) {
      ASSERT_THAT(bedrock::MakeDirectory(disk), IsOk());
    }
    first_path = absl::StrCat(disk, "/x.part", i, ".rar");
    ASSERT_THAT(bedrock::WriteStringToFile(first_path, files[i - 1]), IsOk());
    absl::StrAppend(&sets, first_path, kNul);
  }
  absl::StrAppend(&sets, kNul);
  std::string list = absl::StrCat(directory, "/sets");
  ASSERT_THAT(bedrock::WriteStringToFile(list, sets), IsOk());
  std::string from = absl::StrCat("--sets_from=", list);
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Measure7z({from, json}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0) << run.output;
  // The first volume alone has a record beside the set's.
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun alone,
                       Measure7z({json, first_path}));
  EXPECT_THAT(alone.output,
              AllOf(HasSubstr("2 archives, 1 blocks measured"),
                    HasSubstr("| other volumes not given | 1 | 0 |")));
}

TEST(Measure7zTest, SurveysLooseCdImages) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  constexpr std::string_view kNul("\0", 1);
  constexpr std::string_view kDiscs = "refold/testonly/discs/";
  // One file twice, and two sets.
  std::string sets = absl::StrCat(
      kDiscs, "redump.cue", kNul, kDiscs, "gd_4.raw", kNul, kDiscs, "gd_1.bin",
      kNul, kDiscs, "gd_2.raw", kNul, kDiscs, "gd_3.bin", kNul, kDiscs,
      "gd_5.bin", kNul, kDiscs, "gd_1.bin", kNul, kNul);
  absl::StrAppend(&sets, kDiscs, "clone.img", kNul, kDiscs, "clone.ccd", kNul,
                  kDiscs, "clone.sub", kNul, kNul);
  std::string list = absl::StrCat(directory, "/sets");
  ASSERT_THAT(bedrock::WriteStringToFile(list, sets), IsOk());
  std::string from = absl::StrCat("--sets_from=", list);
  std::string records = absl::StrCat(directory, "/out.json");
  std::string json = absl::StrCat("--json=", records);
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Measure7z({from, json}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0) << run.output;
  EXPECT_THAT(
      run.output,
      AllOf(HasSubstr("2 sets of files, 9 files,"), HasSubstr("| .ccd | 1 |"),
            HasSubstr("| .cue | 1 |"), HasSubstr("| raw images | 6 |"),
            HasSubstr("| subchannel files | 1 |"),
            HasSubstr("| audio, 2352 | 4 |"), Not(HasSubstr("clone")),
            Not(HasSubstr("gd_")), Not(HasSubstr("# Survey of archives"))));
  // The next run has nothing left to read.
  ASSERT_OK_AND_ASSIGN(std::string before, bedrock::ReadFileToString(records));
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun again, Measure7z({from, json}));
  EXPECT_THAT(again.output, HasSubstr("2 sets of files, 9 files,"));
  ASSERT_OK_AND_ASSIGN(std::string after, bedrock::ReadFileToString(records));
  EXPECT_EQ(after, before);
}

TEST(Measure7zTest, TakesOnlySetsForLooseCdImages) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  ASSERT_OK_AND_ASSIGN(std::string archive,
                       bedrock::ReadFileToString(TestFilePath("delta.7z")));
  std::string path = absl::StrCat(directory, "/a.bin");
  ASSERT_THAT(bedrock::WriteStringToFile(path, archive), IsOk());
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Measure7z({path}));
  EXPECT_THAT(run.output, HasSubstr("1 archives, "));
  EXPECT_THAT(run.output, Not(HasSubstr("# Loose CD images")));
}

TEST(Measure7zTest, KeepsSetsOfOneCdImageApart) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  constexpr std::string_view kNul("\0", 1);
  // The names with a number are equal as numbers, and the first set has one of
  // them twice. The third set has a file that is not there.
  std::vector<std::vector<std::string>> sets = {
      {"x1.bin", "x01.bin", "x1.bin", "y.cue"},
      {"x1.bin", "x01.bin", "z.cue"},
      {"x1.bin", "nowhere.cue"}};
  std::string text;
  for (const std::vector<std::string> &set : sets) {
    for (const std::string &name : set) {
      std::string path = absl::StrCat(directory, "/", name);
      if (name != "nowhere.cue") {
        ASSERT_THAT(bedrock::WriteStringToFile(path, name), IsOk());
      }
      absl::StrAppend(&text, path, kNul);
    }
    absl::StrAppend(&text, kNul);
  }
  std::string list = absl::StrCat(directory, "/sets");
  ASSERT_THAT(bedrock::WriteStringToFile(list, text), IsOk());
  std::string records = absl::StrCat(directory, "/out.json");
  std::string from = absl::StrCat("--sets_from=", list);
  std::string json = absl::StrCat("--json=", records);
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Measure7z({from, json}));
  EXPECT_THAT(run.output, AllOf(HasSubstr("3 sets of files, 6 files,"),
                                Not(HasSubstr("# Survey of archives"))));
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun again, Measure7z({from, json}));
  EXPECT_THAT(again.output, HasSubstr("3 sets of files, 6 files,"));
  // The next run read none of the files again.
  ASSERT_OK_AND_ASSIGN(std::string lines, bedrock::ReadFileToString(records));
  std::vector<std::string_view> blocks =
      absl::StrSplit(lines, "\"loose_file\"");
  EXPECT_EQ(blocks.size(), 1 + 6);
}

TEST(Measure7zTest, OpensMoreArchivesThanTheSoftLimitOfFiles) {
  constexpr int kOpenFiles = RLIMIT_NOFILE;
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       bedrock::syscalls::getrlimit(kOpenFiles));
  ASSERT_THAT(bedrock::syscalls::setrlimit(
                  kOpenFiles, {.rlim_cur = 32, .rlim_max = old_limit.rlim_max}),
              IsOk());
  // The program inherits it. The block's 40 archives are open together.
  absl::StatusOr<bedrock::ProgramRun> run =
      Measure7z({TestFilePath("forty.7z")});
  ASSERT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, old_limit), IsOk());
  ASSERT_THAT(run, IsOk());
  EXPECT_EQ(WEXITSTATUS(run->wait_status), 0);
  EXPECT_THAT(run->output, HasSubstr("40 archives, 40 blocks measured"));
}

TEST(Measure7zTest, ItsProgressNamesNoArchive) {
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run,
                       Measure7z({TestFilePath("copy.7z"), "/nowhere.7z"},
                                 bedrock::Capture::kOutput));
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("2 of 2 archives\n"), Not(HasSubstr("copy.7z")),
                    Not(HasSubstr("nowhere"))));
}

TEST(Measure7zTest, GoesOnAfterAnArchiveItCannotMeasure) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Measure7z({"/nowhere.7z", TestFilePath("text.txt"),
                 TestFilePath("bzip2.7z"), TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("4 archives, 1 blocks measured"),
                    HasSubstr("| input or output | 1 | 0 |"),
                    HasSubstr("| not a 7z, zip, rar or tar archive | 1 | 0 |"),
                    HasSubstr("| unsupported (BZip2) | 0 | 1 |")));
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
  std::vector<std::string> argv = {"measure_7z", SpoolFlag(),
                                   TestFilePath("copy.7z")};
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
  // The program inherits both: a write past the limit fails with EFBIG. The
  // records of the first archive fit, and not those of the second.
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       bedrock::syscalls::getrlimit(kFileSize));
  ASSERT_THAT(bedrock::syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  ASSERT_THAT(
      bedrock::syscalls::setrlimit(
          kFileSize, {.rlim_cur = 1500, .rlim_max = old_limit.rlim_max}),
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

TEST(Measure7zTest, AFileThatIsNoRegularOneDoesNotStopIt) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string fifo = absl::StrCat(directory, "/fifo");
  ASSERT_EQ(mkfifo(fifo.c_str(), 0600), 0);
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run,
                       Measure7z({fifo, TestFilePath("copy.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(
      run.output,
      AllOf(HasSubstr("2 archives, 1 blocks measured"),
            HasSubstr("| not a 7z, zip, rar or tar archive | 1 | 0 |")));
}

TEST(Measure7zTest, AnArchiveThatWasAwayIsNotMeasuredAgain) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  std::string path = absl::StrCat(directory, "/a.7z");
  std::string away = absl::StrCat(directory, "/away");
  ASSERT_OK_AND_ASSIGN(std::string bytes,
                       bedrock::ReadFileToString(TestFilePath("copy.7z")));
  ASSERT_THAT(bedrock::WriteStringToFile(path, bytes), IsOk());
  std::string list = absl::StrCat(directory, "/list");
  ASSERT_THAT(bedrock::WriteStringToFile(list, path), IsOk());
  std::string from = absl::StrCat("--paths_from=", list);
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun first, Measure7z({json, from}));
  ASSERT_EQ(std::rename(path.c_str(), away.c_str()), 0);
  ASSERT_THAT(Measure7z({json, from}), IsOk());
  ASSERT_EQ(std::rename(away.c_str(), path.c_str()), 0);
  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun last, Measure7z({json, from}));
  EXPECT_EQ(WEXITSTATUS(last.wait_status), 0);
  EXPECT_EQ(last.output, first.output);
  ASSERT_OK_AND_ASSIGN(
      std::string records,
      bedrock::ReadFileToString(absl::StrCat(directory, "/out.json")));
  std::vector<std::string> blocks = absl::StrSplit(records, "\"block\":");
  EXPECT_EQ(blocks.size(), 2);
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
  EXPECT_THAT(run.output, AllOf(HasSubstr("1 archives, 0 blocks measured"),
                                HasSubstr("## Not measured")));
  // When it can be searched, no failure is left in the records.
  std::string json = absl::StrCat("--json=", directory, "/out.json");
  ASSERT_OK_AND_ASSIGN(run, Measure7z({json, path}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  bedrock::RemoveAll(absl::StrCat(directory, "/", below));
  ASSERT_OK_AND_ASSIGN(run, Measure7z({json, path}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 0);
}

// Runs the program and sends it SIGINT when it first writes something.
absl::StatusOr<bedrock::ProgramRun> Interrupt(
    const std::vector<std::string> &argv) {
  sigset_t interrupt;
  sigemptyset(&interrupt);
  sigaddset(&interrupt, SIGINT);
  ASSIGN_OR_RETURN(sigset_t old_mask, bedrock::syscalls::pthread_sigmask_old(
                                          SIG_BLOCK, interrupt));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(bedrock::syscalls::pthread_sigmask(SIG_SETMASK, old_mask),
                IsOk());
  };
  ASSIGN_OR_RETURN(bedrock::FileDescriptor signals,
                   bedrock::syscalls::signalfd(interrupt));
  bool sent = false;
  auto send_once = [&](std::string_view) {
    if (sent) return;
    sent = true;
    EXPECT_THAT(bedrock::syscalls::kill(getpid(), SIGINT), IsOk());
  };
  return bedrock::RunProgram(
      "refold/measure_7z", argv, bedrock::Capture::kOutput,
      {.on_output = send_once, .forwarded_signals = &signals});
}

TEST(Measure7zTest, ASignalEndsTheRunWithItsSummary) {
  // The program counts the archives as it goes. The counts are far more than
  // a pipe holds, so it cannot end before the signal that is sent when the
  // first of them is read.
  constexpr size_t kArchives = 20'000;
  std::vector<std::string> argv = {"measure_7z", SpoolFlag()};
  argv.resize(2 + kArchives, TestFilePath("copy.7z"));

  ASSERT_OK_AND_ASSIGN(bedrock::ProgramRun run, Interrupt(argv));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("## Decoding whole blocks"),
                    HasSubstr("The run was stopped before the end."),
                    Not(HasSubstr("20000 of 20000"))));
}

TEST(Measure7zTest, ASignalEndsTheBlockThatIsBeingMeasured) {
  // The signal comes when the first is finished. The second takes seconds.
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      Interrupt({"measure_7z", SpoolFlag(), TestFilePath("copy.7z"),
                 TestFilePath("long.7z")}));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("1 archives, 1 blocks measured"),
                    HasSubstr("The run was stopped before the end.")));
}

}  // namespace
}  // namespace refold
