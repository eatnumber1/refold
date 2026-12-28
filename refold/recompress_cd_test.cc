// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
using ::testing::Lt;

// Images of CDs, without a sheet and with one.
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
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*read));
    EXPECT_TRUE(text == bytes);
  }

  // Has an upgrade find a better form of what is stored whole, though a refold
  // whose planner had the number `tried` found none. Returns what that takes.
  absl::StatusOr<uint64_t> UpgradedBytes(const std::string &bytes,
                                         uint32_t tried) {
    ASSIGN_OR_RETURN(ObjectId id, store_->Put(*InMemory(bytes)));
    RETURN_IF_ERROR(store_->AddRoot(id));
    RETURN_IF_ERROR(store_->NoteTried(id, "contents", tried));
    uint64_t saved = 0;
    RETURN_IF_ERROR(
        Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
                [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                  if (one.ok()) saved += one->saved;
                  return one.status();
                }));
    ExpectHas(id, bytes);
    return bytes.size() - saved;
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

constexpr std::string_view kSheet =
    "FILE \"track.bin\" BINARY\n"
    "  TRACK 01 MODE1/2352\n"
    "    INDEX 01 00:00:00\n"
    "  TRACK 02 MODE2/2352\n"
    "    INDEX 01 00:04:00\n"
    "  TRACK 03 AUDIO\n"
    "    INDEX 01 00:06:10\n";

std::array<ZippedFile, 2> DiscWithASheet() {
  return {ZippedFile{.name = "track.cue", .contents = std::string(kSheet)},
          ZippedFile{.name = "track.bin", .contents = MakeCdImage()}};
}

// Its data comes twice, which no hunk of a CHD sees.
TEST_F(RecompressCdTest, ADiscWithASheetIsStoredInTheSmallerForm) {
  StoredContainer alone;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(MakeCdImage(), alone));
  std::string sheet = root_ + "/track.cue";
  ASSERT_THAT(bedrock::WriteStringToFile(sheet, kSheet), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/track.bin", MakeCdImage()),
              IsOk());
  uint64_t most = alone.stored_bytes + 1000;
  ASSERT_OK_AND_ASSIGN(
      StoredDisc dry,
      RecompressDisc(*store_, sheet, {.scratch = root_, .dry_run = true}));
  EXPECT_LT(dry.stored_bytes, most);
  // Nothing may take time here, so all is kept as it is.
  ASSERT_OK_AND_ASSIGN(
      StoredDisc fast,
      RecompressDisc(*store_, sheet,
                     {.scratch = root_,
                      .dry_run = true,
                      .limits = {.seconds = 0, .playing_seconds = 0}}));
  EXPECT_GT(fast.stored_bytes, most);
  ASSERT_OK_AND_ASSIGN(StoredDisc disc,
                       RecompressDisc(*store_, sheet, {.scratch = root_}));
  EXPECT_EQ(disc.stored_bytes, dry.stored_bytes);
  EXPECT_EQ(disc.rebuilt_bytes, MakeCdImage().size());
  EXPECT_EQ(dry.rebuilt_bytes, disc.rebuilt_bytes);
  ASSERT_EQ(disc.files.size(), 2U);
  ASSERT_NO_FATAL_FAILURE(ExpectHas(disc.files[0].id, kSheet));
  ASSERT_NO_FATAL_FAILURE(ExpectHas(disc.files[1].id, MakeCdImage()));

  StoredContainer zip;
  ASSERT_NO_FATAL_FAILURE(
      StoreAndRead(Zip(DiscWithASheet(), ZipProgram::kInfoZip, {"-X"}), zip));
  EXPECT_LT(zip.stored_bytes, alone.stored_bytes * 21 / 20);
}

// A CHD has no form for sound that repeats, but in equal hunks.
TEST_F(RecompressCdTest, ADiscOfRepeatingSoundIsStoredInTheSmallerForm) {
  std::mt19937 random(1);
  std::string loop(90'000, '\0');
  // Quiet samples of 16 bits, which FLAC packs.
  for (size_t i = 0; i < loop.size(); i += 2) {
    loop[i] = static_cast<char>(random() % 128);
  }
  std::string sound;
  while (sound.size() < 400 * kCdSectorBytes) sound += loop;
  sound.resize(400 * kCdSectorBytes);
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/a.bin", sound), IsOk());
  ASSERT_THAT(
      bedrock::WriteStringToFile(root_ + "/a.cue",
                                 "FILE \"a.bin\" BINARY\n"
                                 "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      StoredDisc disc,
      RecompressDisc(*store_, root_ + "/a.cue", {.scratch = root_}));
  EXPECT_LT(disc.stored_bytes, 2 * loop.size());
  ASSERT_EQ(disc.files.size(), 2U);
  ASSERT_NO_FATAL_FAILURE(ExpectHas(disc.files[1].id, sound));
}

// An image that begins with sound is known only by its sheet, and xz packs
// sound badly.
TEST_F(RecompressCdTest, ADiscThatBeginsWithSoundStaysAChd) {
  std::mt19937 random(1);
  std::string image =
      MakeCdImage().substr(460 * kCdSectorBytes) +
      MakeCdSectors(CdSectorKind::kMode1, 4, /*frame=*/380, random);
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/a.bin", image), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(
                  root_ + "/a.cue",
                  "FILE \"a.bin\" BINARY\n"
                  "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                  "  TRACK 02 MODE1/2352\n    INDEX 01 00:03:05\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      StoredDisc disc,
      RecompressDisc(*store_, root_ + "/a.cue", {.scratch = root_}));
  ASSERT_EQ(disc.files.size(), 2U);
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                       store_->FindRecipe(disc.files[1].id));
  ASSERT_TRUE(recipe.has_value());
  EXPECT_EQ(recipe->function, "chd-image");
}

// Its image is no file, and each file is a part of it.
TEST_F(RecompressCdTest, ADiscInSeveralFilesIsStoredInTheSmallerForm) {
  std::string image = MakeCdImage();
  const std::array<std::pair<std::string, std::string>, 4> kFiles = {{
      {"disc.cue",
       "FILE \"1.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
       "FILE \"2.bin\" BINARY\n  TRACK 02 MODE2/2352\n    INDEX 01 00:00:00\n"
       "FILE \"3.bin\" BINARY\n  TRACK 03 AUDIO\n    INDEX 01 00:00:00\n"},
      {"1.bin", image.substr(0, 300 * kCdSectorBytes)},
      {"2.bin", image.substr(300 * kCdSectorBytes, 160 * kCdSectorBytes)},
      {"3.bin", image.substr(460 * kCdSectorBytes)},
  }};
  std::vector<ZippedFile> zipped;
  for (const auto &[name, contents] : kFiles) {
    ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/" + name, contents),
                IsOk());
    zipped.push_back({.name = name, .contents = contents});
  }
  StoredContainer alone;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(image, alone));
  for (bool dry_run : {true, false}) {
    ASSERT_OK_AND_ASSIGN(
        StoredDisc disc,
        RecompressDisc(*store_, root_ + "/disc.cue",
                       {.scratch = root_, .dry_run = dry_run}));
    EXPECT_LT(disc.stored_bytes, alone.stored_bytes + 1000);
    EXPECT_EQ(disc.rebuilt_bytes, image.size());
    ASSERT_EQ(disc.files.size(), 4U);
    for (size_t i = 0; i < 4 && !dry_run; ++i) {
      EXPECT_EQ(disc.files[i].name, kFiles[i].first);
      ASSERT_NO_FATAL_FAILURE(ExpectHas(disc.files[i].id, kFiles[i].second));
    }
  }
  StoredContainer zip;
  ASSERT_NO_FATAL_FAILURE(
      StoreAndRead(Zip(zipped, ZipProgram::kInfoZip, {"-X"}), zip));
  EXPECT_LT(zip.stored_bytes, alone.stored_bytes * 21 / 20);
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
  // Packed as any file it takes more.
  EXPECT_THAT(UpgradedBytes(MakeCdImage(), /*tried=*/3),
              IsOkAndHolds(Lt(550'000U)));
}

// Before, a disc with a sheet was a CHD, which takes more.
TEST_F(RecompressCdTest, AnUpgradeFindsTheSmallerFormOfADiscInAZip) {
  std::string zip = Zip(DiscWithASheet(), ZipProgram::kInfoZip, {"-X"});
  EXPECT_THAT(UpgradedBytes(zip, /*tried=*/4), IsOkAndHolds(Lt(550'000U)));
}

}  // namespace
}  // namespace refold
