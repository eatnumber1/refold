// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_paths.h"

#include <string>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(FindArchivesTest, FindsTheArchivesBelowADirectorySorted) {
  ASSERT_OK_AND_ASSIGN(std::string root, bedrock::MakeTempDirectory(
                                             ::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(root); };
  std::string below = absl::StrCat(root, "/b\n");
  ASSERT_THAT(bedrock::MakeDirectory(below), IsOk());
  for (std::string path :
       {absl::StrCat(root, "/z.7z"), absl::StrCat(root, "/a.ZIP"),
        absl::StrCat(root, "/a.txt"), absl::StrCat(root, "/b.rar"),
        absl::StrCat(root, "/c.Tar"), absl::StrCat(root, "/c.tar.GZ"),
        absl::StrCat(root, "/c.gz"), absl::StrCat(root, "/c.txz"),
        absl::StrCat(below, "/\xFF.7Z")}) {
    ASSERT_THAT(bedrock::WriteStringToFile(path, ""), IsOk());
  }
  // Neither a directory with an archive's name nor a link is an archive.
  ASSERT_THAT(bedrock::MakeDirectory(absl::StrCat(root, "/d.7z")), IsOk());
  ASSERT_THAT(bedrock::syscalls::symlinkat("z.7z", bedrock::DirFd::kCwd,
                                           absl::StrCat(root, "/link.7z")),
              IsOk());

  bedrock::TerminationFlag stop;
  ArchivePaths found = FindArchives(root, stop);
  EXPECT_THAT(
      found.paths,
      ElementsAre(absl::StrCat(root, "/a.ZIP"), absl::StrCat(below, "/\xFF.7Z"),
                  absl::StrCat(root, "/b.rar"), absl::StrCat(root, "/c.Tar"),
                  absl::StrCat(root, "/c.tar.GZ"), absl::StrCat(root, "/c.txz"),
                  absl::StrCat(root, "/z.7z")));
  EXPECT_THAT(found.errors, IsEmpty());
  // Told to stop, it searches no more directories.
  bedrock::TerminationFlag stopped;
  stopped.Set();
  EXPECT_THAT(FindArchives(root, stopped).paths, IsEmpty());
  // A slash at the end is not doubled.
  EXPECT_THAT(FindArchives(absl::StrCat(below, "/"), stop).paths,
              ElementsAre(absl::StrCat(below, "/\xFF.7Z")));
}

TEST(FindArchivesTest, APathThatIsNoDirectoryIsTakenAsItIs) {
  EXPECT_THAT(FindArchives("/nowhere/a.exe", bedrock::TerminationFlag()).paths,
              ElementsAre("/nowhere/a.exe"));
}

}  // namespace
}  // namespace refold
