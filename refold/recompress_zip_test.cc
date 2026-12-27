// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::IsEmpty;

class RecompressZipTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         bedrock::MakeTempDirectory(testing::TempDir(), "zip"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredZip> Recompress(std::string_view bytes,
                                       bool dry_run = false) {
    std::string path = root_ + "/a.zip";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressZip(*store_, path, {.scratch = root_, .dry_run = dry_run});
  }

  // Stores an archive and reads it back.
  void StoreAndRead(std::string_view bytes, StoredZip &stored) {
    ASSERT_OK_AND_ASSIGN(stored, Recompress(bytes));
    EXPECT_EQ(stored.size, bytes.size());
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*read));
    EXPECT_TRUE(whole == bytes);
    EXPECT_THAT(store_->Verify(stored.id), IsOk());
    // From the middle, of a new reader, which has nothing at hand.
    ASSERT_OK_AND_ASSIGN(read, store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string middle,
                         ReadText(*read, bytes.size() / 2, bytes.size() / 4));
    EXPECT_TRUE(middle == bytes.substr(bytes.size() / 2, bytes.size() / 4));
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

absl::StatusOr<std::string> TestFile(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

TEST_F(RecompressZipTest, AZipOfEachProgramComesBackFromFewerBytes) {
  // 7-Zip's own Deflate takes a larger record, and the members are small.
  for (std::string_view name : {"torrentzip.zip", "info_zip.zip"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredZip stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_EQ(stored.facts.archives, 1);
    EXPECT_EQ(stored.facts.members, 2);
    EXPECT_EQ(stored.facts.rebuilt_members, 2);
    EXPECT_LT(stored.facts.record_bytes, 1000);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(false));
  }
}

TEST_F(RecompressZipTest, AZipThatWouldNotBeSmallerIsStoredAsItIs) {
  for (std::string_view name : {"7zip_deflate.zip", "deflate64.zip",
                                "bzip2.zip", "lzma.zip", "encrypted.zip"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredZip stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_EQ(stored.stored_bytes, stored.size);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(true));
  }
}

TEST_F(RecompressZipTest, ADiscInAZipInAZipIsStoredAsALooseOneIs) {
  ASSERT_OK_AND_ASSIGN(StoredDisc disc,
                       RecompressDisc(*store_, TestFilePath("discs/clone.ccd"),
                                      {.scratch = root_, .dry_run = true}));
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("disc.zip"));
  StoredZip stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.facts.rebuilt_members, 3);
  // The record, the headers and the recipes.
  constexpr uint64_t kMore = 4096;
  EXPECT_LT(stored.stored_bytes, disc.stored_bytes + kMore);

  ASSERT_OK_AND_ASSIGN(std::string outer, TestFile("disc_twice.zip"));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(outer, stored));
  EXPECT_EQ(stored.facts.archives, 2);
  // Info-ZIP stores the inner archive.
  EXPECT_EQ(stored.facts.rebuilt_members, 4);
  // The text takes less than 200,000 bytes.
  EXPECT_LT(stored.stored_bytes, disc.stored_bytes + kMore + 200'000);
}

TEST_F(RecompressZipTest, ADryRunSaysTheSameAndStoresNothing) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("disc_twice.zip"));
  ASSERT_OK_AND_ASSIGN(StoredZip dry, Recompress(zip, /*dry_run=*/true));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StoredZip stored, Recompress(zip));
  EXPECT_EQ(dry.id, stored.id);
  EXPECT_EQ(dry.stored_bytes, stored.stored_bytes);
}

TEST_F(RecompressZipTest, OfACutZipWhatIsThereIsUnpacked) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("info_zip.zip"));
  // The text comes first, and is cut in its middle, or the directory is.
  for (size_t size : {size_t{150'000}, zip.size() - 30}) {
    SCOPED_TRACE(size);
    StoredZip stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip.substr(0, size), stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_EQ(stored.facts.without_directory, 1);
    EXPECT_EQ(stored.facts.cut_members, size == 150'000 ? 1 : 0);
  }
}

TEST_F(RecompressZipTest, AfterADamagedMemberTheNextIsUnpackedAllTheSame) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("info_zip.zip"));
  std::mt19937 random(1);
  std::generate_n(zip.begin() + 100'000, 50'000,
                  [&] { return static_cast<char>(random()); });
  StoredZip stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.facts.without_directory, 0);
  EXPECT_EQ(stored.facts.cut_members, 1);
  EXPECT_EQ(stored.facts.rebuilt_members, 2);
}

// No program writes these: members without a byte, one with a size that is
// wrong, and bytes around the archive.
TEST_F(RecompressZipTest, AStrangeZipComesBack) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i, " ");
  FakeZip zip = {
      .members = {{.name = "directory/", .level = {}},
                  {.name = "empty"},
                  {.name = "a.txt", .contents = text, .descriptor = true},
                  {.name = "b.txt", .contents = text, .level = 1},
                  {.name = "c.txt", .contents = text, .level = {}}}};
  std::string bytes = zip.Bytes();
  StoredZip stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(bytes, stored));
  EXPECT_EQ(stored.facts.rebuilt_members, 2);
  EXPECT_EQ(stored.facts.damaged_members, 0);
  uint64_t alone = stored.stored_bytes;
  EXPECT_LT(alone, stored.size);
  ASSERT_NO_FATAL_FAILURE(
      StoreAndRead(absl::StrCat("in front", bytes), stored));
  EXPECT_LT(stored.stored_bytes, alone + 100);
  // Without its directory, from the headers alone.
  bytes.resize(bytes.find("PK\x01\x02"));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(bytes, stored));
  EXPECT_EQ(stored.facts.without_directory, 1);
  EXPECT_EQ(stored.facts.rebuilt_members, 2);
  EXPECT_EQ(stored.facts.stored_members, 2);
}

TEST_F(RecompressZipTest, WhatIsNoZipIsRefused) {
  for (std::string_view bytes : {"", "PK", "no zip at all"}) {
    EXPECT_THAT(Recompress(bytes),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace refold
