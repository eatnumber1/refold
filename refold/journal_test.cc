// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/journal.h"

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
