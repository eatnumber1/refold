// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/journal.h"

// NOLINTNEXTLINE(modernize-deprecated-headers): the SIG* names' header.
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/survey.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::UnorderedElementsAre;

class JournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        directory_, bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
    path_ = absl::StrCat(directory_, "/survey.json");
  }
  void TearDown() override { bedrock::RemoveAll(directory_); }

  absl::StatusOr<std::unique_ptr<Journal>> Open(
      std::vector<uint64_t> spacings = {4096}) const {
    return Journal::Open(path_, directory_, spacings);
  }
  const std::string &path() const { return path_; }

 private:
  std::string directory_;
  std::string path_;
};

constexpr std::string_view kArchive = "a.7z";

FileVersion Version(uint64_t size = 10, int64_t modified_ns = 5) {
  return {
      .path = std::string(kArchive), .size = size, .modified_ns = modified_ns};
}

TEST_F(JournalTest, AnotherRunGoesOnFromWhatIsFinished) {
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
    ASSERT_THAT(journal->AddBlock(Version(), 0, {{"n", 1}}), IsOk());
    EXPECT_FALSE(journal->IsFinished(Version()));
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json{{"n", 1}}));
  EXPECT_THAT(journal->FindBlock(Version(), 1), IsOkAndHolds(Json()));
  EXPECT_FALSE(journal->IsFinished(Version()));
  ASSERT_THAT(journal->AddArchive(Version(), {{"files", 2}}), IsOk());
  EXPECT_TRUE(journal->IsFinished(Version()));
  journal.reset();
  ASSERT_OK_AND_ASSIGN(journal, Open());
  EXPECT_TRUE(journal->IsFinished(Version()));
  // Its names are for the owner alone.
  ASSERT_OK_AND_ASSIGN(struct stat stat, bedrock::syscalls::fstatat(
                                             bedrock::DirFd::kCwd, path()));
  EXPECT_EQ(stat.st_mode & 0777, 0600);
}

TEST_F(JournalTest, AFileThatHasChangedIsAnotherFile) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  ASSERT_THAT(journal->AddBlock(Version(), 0, {{"n", 1}}), IsOk());
  ASSERT_THAT(journal->AddArchive(Version(), {{"files", 1}}), IsOk());
  for (const FileVersion &other : {Version(11), Version(10, 6)}) {
    EXPECT_FALSE(journal->IsFinished(other));
    EXPECT_THAT(journal->FindBlock(other, 0), IsOkAndHolds(Json()));
  }
  // The records of its old self are left out.
  ASSERT_THAT(journal->AddArchive(Version(11), {{"files", 2}}), IsOk());
  std::vector<Json> archives;
  std::vector<Json> blocks;
  ASSERT_THAT(journal->ForEachArchive(
                  [&](const Json &archive) { archives.push_back(archive); },
                  [&](const Json &block) { blocks.push_back(block); }),
              IsOk());
  EXPECT_THAT(archives, UnorderedElementsAre(Json{{"files", 2}}));
  EXPECT_THAT(blocks, ::testing::IsEmpty());
}

TEST_F(JournalTest, WhatMayGoBetterIsTriedAgain) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  Json retry = {{"reason", "memory"}, {"retry", true}};
  ASSERT_THAT(journal->AddBlock(Version(), 0, retry), IsOk());
  ASSERT_THAT(journal->AddArchive(Version(), {{"retry", true}}), IsOk());
  EXPECT_FALSE(journal->IsFinished(Version()));
  EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json()));
}

TEST_F(JournalTest, AFormatThatAnOlderVersionDidNotKnowIsTriedAgain) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  for (const char *reason : {"not 7z", "not a 7z or zip archive"}) {
    ASSERT_THAT(journal->AddArchive(Version(), {{"reason", reason}}), IsOk());
    EXPECT_FALSE(journal->IsFinished(Version()));
  }
  ASSERT_THAT(journal->AddArchive(Version(), {{"reason", "damaged"}}), IsOk());
  EXPECT_TRUE(journal->IsFinished(Version()));
  // What no version writes is no reason to end.
  ASSERT_THAT(journal->AddArchive(Version(), 5), IsOk());
  ASSERT_THAT(journal->AddArchive(Version(), {{"reason", 5}}), IsOk());
}

TEST_F(JournalTest, ALineThatWasCutShortIsWrittenAgain) {
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
    ASSERT_THAT(journal->AddBlock(Version(), 0, {{"n", 1}}), IsOk());
    ASSERT_THAT(journal->AddBlock(Version(), 1, {{"n", 2}}), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string text, bedrock::ReadFileToString(path()));
  text.resize(text.size() - 5);
  ASSERT_THAT(bedrock::WriteStringToFile(path(), text), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
    EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json{{"n", 1}}));
    EXPECT_THAT(journal->FindBlock(Version(), 1), IsOkAndHolds(Json()));
    ASSERT_THAT(journal->AddBlock(Version(), 1, {{"n", 3}}), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  EXPECT_THAT(journal->FindBlock(Version(), 1), IsOkAndHolds(Json{{"n", 3}}));
}

TEST_F(JournalTest, AFailureToOpenAFileLosesNothingOfIt) {
  std::vector<Json> archives;
  auto collect = [&](const Journal &journal) {
    archives.clear();
    return journal.ForEachArchive(
        [&](const Json &archive) { archives.push_back(archive); },
        [](const Json &) {});
  };
  Json failure = {{"reason", "input or output"}};
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
    ASSERT_THAT(journal->AddBlock(Version(), 0, {{"n", 1}}), IsOk());
    ASSERT_THAT(journal->AddFailure(Version().path, failure), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json{{"n", 1}}));
  ASSERT_THAT(collect(*journal), IsOk());
  EXPECT_THAT(archives, UnorderedElementsAre(failure));
  ASSERT_THAT(journal->AddArchive(Version(), {{"files", 1}}), IsOk());
  // Nor does it hide what was finished.
  ASSERT_THAT(journal->AddFailure(Version().path, failure), IsOk());
  EXPECT_TRUE(journal->IsFinished(Version()));
  ASSERT_THAT(collect(*journal), IsOk());
  EXPECT_THAT(archives, UnorderedElementsAre(Json{{"files", 1}}));
}

TEST_F(JournalTest, ADirectoryThatCanBeSearchedAgainIsForgotten) {
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
    ASSERT_THAT(journal->AddFailure("d", {{"reason", "x"}}), IsOk());
    ASSERT_THAT(journal->ClearFailure("d"), IsOk());
    ASSERT_THAT(journal->ClearFailure("never failed"), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  int records = 0;
  ASSERT_THAT(journal->ForEachArchive([&](const Json &) { ++records; },
                                      [&](const Json &) { ++records; }),
              IsOk());
  EXPECT_EQ(records, 0);
}

TEST_F(JournalTest, OnlyOneRunAtATimeWritesAFile) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition));
  journal.reset();
  EXPECT_THAT(Open(), IsOk());
}

TEST_F(JournalTest, AfterARecordThatWasCutNoOtherIsWritten) {
  constexpr int kFileSize = RLIMIT_FSIZE;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  ASSERT_THAT(journal->AddBlock(Version(), 0, {{"n", 1}}), IsOk());
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       bedrock::syscalls::getrlimit(kFileSize));
  ASSERT_THAT(bedrock::syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  ASSERT_THAT(bedrock::syscalls::setrlimit(
                  kFileSize, {.rlim_cur = 200, .rlim_max = old_limit.rlim_max}),
              IsOk());
  absl::Status cut =
      journal->AddBlock(Version(), 1, {{"text", std::string(200, 'x')}});
  ASSERT_THAT(bedrock::syscalls::setrlimit(kFileSize, old_limit), IsOk());
  ASSERT_THAT(bedrock::syscalls::sigaction(SIGXFSZ, SIG_DFL), IsOk());
  EXPECT_FALSE(cut.ok());
  // There is room again, but the line has no end.
  EXPECT_EQ(journal->AddBlock(Version(), 2, {{"n", 3}}), cut);
  EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json{{"n", 1}}));
  journal.reset();
  ASSERT_OK_AND_ASSIGN(journal, Open());
  EXPECT_THAT(journal->FindBlock(Version(), 0), IsOkAndHolds(Json{{"n", 1}}));
  EXPECT_THAT(journal->FindBlock(Version(), 1), IsOkAndHolds(Json()));
}

TEST_F(JournalTest, RefusesAFileThatItWouldSpoil) {
  ASSERT_THAT(Open(), IsOk());
  EXPECT_THAT(Open({8192}), StatusIs(absl::StatusCode::kFailedPrecondition));
  for (std::string_view other : {"another file\n", "without an end", "{}\n"}) {
    ASSERT_THAT(bedrock::WriteStringToFile(path(), other), IsOk());
    EXPECT_THAT(Open(), StatusIs(absl::StatusCode::kFailedPrecondition));
    EXPECT_THAT(bedrock::ReadFileToString(path()), IsOkAndHolds(other));
  }
}

TEST_F(JournalTest, TextThatIsNotUtf8DoesNotStopIt) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Journal> journal, Open());
  EXPECT_THAT(journal->AddArchive(Version(), {{"detail", "\xFF"}}), IsOk());
}

}  // namespace
}  // namespace refold
