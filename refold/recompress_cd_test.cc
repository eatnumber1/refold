// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sector.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;

// Images of CDs that have no sheet.
class RecompressCdTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         bedrock::MakeTempDirectory(testing::TempDir(), "cd"));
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
    ASSERT_NO_FATAL_FAILURE(ExpectHas(stored.id, bytes));
  }
  void ExpectHas(const ObjectId &id, std::string_view bytes) {
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*read));
    EXPECT_TRUE(text == bytes);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressCdTest, StoresWhatTheSectorsHold) {
  std::string image = MakeCdImage();
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(image, stored));
  EXPECT_EQ(stored.facts.cds.images, 1U);
  EXPECT_EQ(stored.facts.cds.sectors, image.size() / kCdSectorBytes);
  EXPECT_EQ(stored.facts.cds.audio_sectors, 230U);
  EXPECT_EQ(stored.facts.cds.whole_sectors, 1U);
  // Half a byte for each of 16 values, and less than 5 bits for each sample of
  // the sound, of which 3 are noise. The first 150 sectors come twice.
  constexpr uint64_t kPacked = (150 + 20 * 7) * 1024 + 20 * 1162 + 2352;
  constexpr uint64_t kSound = uint64_t{230} * 588 * 2 * 5 / 8;
  EXPECT_LT(stored.stored_bytes, kPacked * 21 / 20 + kSound);
}

TEST_F(RecompressCdTest, AnImageInARarOrAZipIsStoredAsALooseOneIs) {
  StoredContainer loose;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(MakeCdImage(), loose));
  // With what makes the archive again.
  uint64_t most = loose.stored_bytes * 21 / 20;

  std::string path = TestFilePath("rar/track/track.rar");
  ASSERT_OK_AND_ASSIGN(StoredRar rar,
                       RecompressRar(*store_, path, {.scratch = root_}));
  EXPECT_EQ(rar.facts.cds.images, 1U);
  EXPECT_LT(rar.stored_bytes, most);
  ASSERT_EQ(rar.volumes.size(), 1U);
  ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
  ASSERT_NO_FATAL_FAILURE(ExpectHas(rar.volumes[0].id, bytes));

  StoredContainer zip;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(
      Zip(std::array{ZippedFile{.name = "a.img", .contents = MakeCdImage()}},
          ZipProgram::kInfoZip, {"-X"}),
      zip));
  EXPECT_EQ(zip.facts.cds.images, 1U);
  EXPECT_LT(zip.stored_bytes, most);
}

// A sector whose sync pattern is damaged counts as sound too.
TEST_F(RecompressCdTest, NoiseIsStoredAsItIs) {
  std::mt19937 random(1);
  std::string image =
      MakeCdSectors(CdSectorKind::kMode1, 2, /*frame=*/150, random, 16) +
      MakeCdSectors(CdSectorKind::kRaw, 1, /*frame=*/0, random);
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(image, stored));
  EXPECT_EQ(stored.facts.cds.audio_sectors, 1U);
}

// As the music of old games does, and not at the length of a CHD's hunks, which
// has the same hunk only once.
TEST_F(RecompressCdTest, SoundThatRepeatsItselfIsPacked) {
  std::mt19937 random(1);
  std::string loop = MakeCdSectors(CdSectorKind::kRaw, 40, 0, random, 16);
  loop.resize(90'000);
  std::string sound;
  while (sound.size() < 400 * kCdSectorBytes) sound += loop;
  sound.resize(400 * kCdSectorBytes);
  std::string data =
      MakeCdSectors(CdSectorKind::kMode1, 2, /*frame=*/150, random, 16);
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(data + sound, stored));
  EXPECT_EQ(stored.facts.cds.audio_sectors, 400U);
  EXPECT_LT(stored.stored_bytes, data.size() + loop.size());
}

// Such as a zip archive on a disc of nothing else.
TEST_F(RecompressCdTest, WhatIsInTheDataIsPlannedToo) {
  std::mt19937 random(1);
  std::string text;
  while (text.size() < 400'000) text += static_cast<char>('a' + random() % 4);
  std::string zip = Zip(std::array{ZippedFile{.name = "a", .contents = text}},
                        ZipProgram::kInfoZip, {"-X"});
  // Up to the end of a sector, as a comment of the archive.
  size_t comment = 2048 - zip.size() % 2048;
  zip[zip.size() - 2] = static_cast<char>(comment & 0xFF);
  zip[zip.size() - 1] = static_cast<char>(comment >> 8);
  zip.append(comment, ' ');
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(MakeMode1Image(zip), stored));
  EXPECT_EQ(stored.facts.cds.images, 1U);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 1U);
}

TEST_F(RecompressCdTest, ADryRunSaysTheSameAndStoresNothing) {
  ASSERT_OK_AND_ASSIGN(StoredContainer dry,
                       Recompress(MakeCdImage(), /*dry_run=*/true));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(MakeCdImage()));
  EXPECT_EQ(dry.id, stored.id);
  EXPECT_EQ(dry.stored_bytes, stored.stored_bytes);
}

// Its sectors are not where they are looked for. It is a CD all the same, and
// is not refused.
TEST_F(RecompressCdTest, AnImageWithSubchannelDataIsStoredAsItIs) {
  std::string image = MakeCdImage();
  std::string with_more;
  for (size_t at = 0; at < 4 * kCdSectorBytes; at += kCdSectorBytes) {
    with_more += image.substr(at, kCdSectorBytes) + std::string(96, '\0');
  }
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(with_more, stored));
  EXPECT_EQ(stored.facts.cds.unplanned, 1U);
  EXPECT_EQ(stored.facts.cds.images, 0U);
  EXPECT_EQ(stored.stored_bytes, with_more.size());
}

TEST_F(RecompressCdTest, AnUpgradeFindsAnImageThatIsStoredWhole) {
  std::string image = MakeCdImage();
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(image)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // As by a refold that knew no such image.
  ASSERT_THAT(store_->NoteTried(id, "contents", 3), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  // Packed as any file it takes more.
  EXPECT_LT(image.size() - saved, 550'000U);
  ASSERT_NO_FATAL_FAILURE(ExpectHas(id, image));
}

}  // namespace
}  // namespace refold
