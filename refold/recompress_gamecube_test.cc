// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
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
#include "refold/testonly/real_zip.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::IsEmpty;

// One made-up disc: as it is, with zeros for padding, with its files moved
// together by NKit's own program, and each as a GCZ of nod's own program.
std::string ReadDisc(std::string_view name) {
  absl::StatusOr<std::string> file = bedrock::ReadFileToString(
      absl::StrCat("refold/testonly/gamecube/", name));
  EXPECT_TRUE(file.ok()) << file.status();
  return file.value_or("");
}

class RecompressGameCubeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "gamecube"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes,
                                             bool dry_run = false) {
    std::string path = root_ + "/file";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path,
                               {.scratch = root_, .dry_run = dry_run});
  }

  // Fails unless the store gives the file back from what it was stored as.
  void StoreAndRead(std::string_view bytes, StoredContainer &stored) {
    ASSERT_OK_AND_ASSIGN(stored, Recompress(bytes));
    EXPECT_EQ(stored.size, bytes.size());
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*read));
    EXPECT_TRUE(text == bytes);
  }

  // Of what the file is made from, the bytes that no file before it has.
  uint64_t NewBytes(const StoredContainer &stored) {
    uint64_t bytes = 0;
    for (const auto &[id, size] : stored.kept) {
      if (seen_.insert(id.Hex()).second) bytes += size;
    }
    return bytes;
  }

  std::string root_;
  std::unique_ptr<Store> store_;
  std::set<std::string> seen_;
};

TEST_F(RecompressGameCubeTest, EveryFormOfADiscComesBackFromOneCopy) {
  uint64_t first = 0;
  for (std::string_view name : {"padded.iso", "padded.gcz", "wiped.iso",
                                "wiped.gcz", "moved.iso", "moved.gcz"}) {
    SCOPED_TRACE(name);
    StoredContainer stored;
    StoreAndRead(ReadDisc(name), stored);
    EXPECT_EQ(stored.facts.gamecube.discs, 1U);
    EXPECT_EQ(stored.facts.gamecube.gczs, name.ends_with(".gcz") ? 1U : 0U);
    EXPECT_EQ(stored.facts.gamecube.kept_gcz_blocks, 0U);
    uint64_t added = NewBytes(stored);
    if (first == 0) {
      first = added;
      // Half of the 1.2 MB in the files is noise.
      EXPECT_LT(first, 800'000U);
    } else {
      // The header, the table, the map, and 8 bytes for each block of a GCZ.
      EXPECT_LT(added, 4'000U);
    }
  }
}

TEST_F(RecompressGameCubeTest, ADiscInAZipIsStoredAsALooseOneIs) {
  StoredContainer loose;
  StoreAndRead(ReadDisc("padded.iso"), loose);
  NewBytes(loose);
  const std::array kFiles = {
      ZippedFile{.name = "a.iso", .contents = ReadDisc("padded.iso")},
      ZippedFile{.name = "b.gcz", .contents = ReadDisc("moved.gcz")}};
  StoredContainer zipped;
  StoreAndRead(Zip(kFiles, ZipProgram::kInfoZip, {"-X"}), zipped);
  EXPECT_EQ(zipped.facts.zips.archives, 1U);
  EXPECT_EQ(zipped.facts.gamecube.discs, 2U);
  EXPECT_EQ(zipped.facts.gamecube.gczs, 1U);
  EXPECT_LT(NewBytes(zipped), loose.stored_bytes / 4);
}

TEST_F(RecompressGameCubeTest, ADryRunSaysTheSameAndStoresNothing) {
  std::string gcz = ReadDisc("moved.gcz");
  ASSERT_OK_AND_ASSIGN(StoredContainer dry, Recompress(gcz, /*dry_run=*/true));
  EXPECT_THAT(store_->List(), absl_testing::IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(gcz));
  EXPECT_EQ(dry.id, stored.id);
  EXPECT_EQ(dry.stored_bytes, stored.stored_bytes);
}

TEST_F(RecompressGameCubeTest, AnUpgradeFindsADiscThatIsStoredWhole) {
  std::string iso = ReadDisc("padded.iso");
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(iso)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // As by a refold that knew no discs.
  ASSERT_THAT(store_->NoteTried(id, "contents", 2), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  // The padding cannot be packed.
  EXPECT_GT(saved + 800'000, iso.size());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), absl_testing::IsOkAndHolds(iso));
}

TEST_F(RecompressGameCubeTest, WhatIsDamagedComesBack) {
  std::string iso = ReadDisc("padded.iso");
  StoredContainer stored;
  StoreAndRead(iso.substr(0, 1'000'001), stored);
  // The number of files.
  iso[0x14000 + 9] = '\x7F';
  StoreAndRead(iso, stored);
  std::string gcz = ReadDisc("padded.gcz");
  gcz[gcz.size() / 2] ^= 1;
  gcz += "and more";
  StoreAndRead(gcz, stored);
  EXPECT_EQ(stored.facts.gamecube.kept_gcz_blocks, 1U);
}

// It is a disc all the same, and is not refused.
TEST_F(RecompressGameCubeTest, ADiscThatCannotBePlannedIsStoredAsItIs) {
  std::string gcz = ReadDisc("padded.gcz");
  // Runs of 32 bytes, each of another byte: more pieces than a map may have.
  std::string iso = ReadDisc("wiped.iso");
  iso.resize(size_t{40} << 20);
  for (size_t at = size_t{2} << 20; at < iso.size(); ++at) {
    iso[at] = static_cast<char>(at / 32 % 251);
  }
  for (const std::string &file :
       {gcz.substr(0, 40), gcz.substr(0, gcz.size() - 1), iso}) {
    StoredContainer stored;
    StoreAndRead(file, stored);
    EXPECT_EQ(stored.stored_bytes, file.size());
    EXPECT_EQ(stored.facts.gamecube.unplanned, 1U);
    EXPECT_EQ(stored.facts.gamecube.discs, 0U);
  }
}

TEST_F(RecompressGameCubeTest, AnImageThatIsTooLargeStaysInItsGcz) {
  std::string gcz = ReadDisc("wiped.gcz");
  std::string path = root_ + "/file";
  ASSERT_THAT(bedrock::WriteStringToFile(path, gcz), IsOk());
  uint64_t size = ReadDisc("wiped.iso").size();
  for (uint64_t most : {size - 1, size}) {
    ASSERT_OK_AND_ASSIGN(
        StoredContainer stored,
        RecompressContainer(*store_, path,
                            {.scratch = root_, .most_unpacked = most}));
    EXPECT_EQ(stored.facts.gamecube.discs, most == size ? 1U : 0U);
    EXPECT_EQ(stored.facts.gamecube.unplanned, most == size ? 0U : 1U);
  }
}

TEST_F(RecompressGameCubeTest, WhatIsNoDiscIsRefused) {
  for (const std::string &file :
       {std::string(), std::string(5000, 'x'), std::string(5000, '\0')}) {
    EXPECT_THAT(Recompress(file), StatusIs(absl::StatusCode::kInvalidArgument));
  }
  EXPECT_THAT(store_->List(), absl_testing::IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace refold
