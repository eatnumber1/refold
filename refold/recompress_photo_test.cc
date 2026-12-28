// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/lossless_jpeg.h"
#include "refold/raw_photo_plan.h"
#include "refold/recompress.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/test_archives.h"
#include "refold/tiff.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::IsSupersetOf;
using ::testing::Lt;

constexpr FakeSensor kSensor = {.width = 480, .rows = 320};

class RecompressPhotoTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "photo"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes,
                                             bool dry_run) {
    std::string path = root_ + "/photo";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path,
                               {.scratch = root_, .dry_run = dry_run});
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressPhotoTest, AnUncompressedPhotoIsStoredInLess) {
  std::string photo = FakeArw(kSensor);
  ASSERT_OK_AND_ASSIGN(StoredContainer tried,
                       Recompress(photo, /*dry_run=*/true));
  EXPECT_THAT(store_->Get(tried.id), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(photo, /*dry_run=*/false));
  EXPECT_THAT(stored.stored_bytes, Eq(tried.stored_bytes));
  EXPECT_THAT(stored.stored_bytes, Lt(photo.size() * 6 / 10));
  EXPECT_THAT(stored.facts.photos.files, Eq(1U));
  EXPECT_THAT(stored.facts.photos.pictures, Eq(1U));
  EXPECT_THAT(stored.facts.photos.picture_bytes,
              Eq(kSensor.width * kSensor.rows * 2));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
  EXPECT_TRUE(all == photo);
}

TEST_F(RecompressPhotoTest, APhotoOfALytroCameraIsStoredInLess) {
  constexpr FakeSensor kLenses = {
      .width = 480, .rows = 320, .noise = 2, .has_lenses = true};
  std::string photo = FakeLfr(kLenses);
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(photo, /*dry_run=*/false));
  EXPECT_THAT(stored.stored_bytes, Lt(photo.size() * 7 / 10));
  EXPECT_THAT(stored.facts.photos.files, Eq(1U));
  EXPECT_THAT(stored.facts.photos.picture_bytes,
              Eq(kLenses.width * kLenses.rows / 4 * 5));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
  EXPECT_TRUE(all == photo);
}

// Its directories may say what is not so. Whatever comes of it is either
// refused or comes back.
TEST_F(RecompressPhotoTest, DamageInTheDirectoriesLosesNothing) {
  std::string photo = FakeArw({.width = 160, .rows = 96});
  size_t stored_photos = 0;
  constexpr size_t kDirectories = 64 + 2 + 7 * 12 + 4;
  for (size_t i = 0; i < kDirectories; ++i) {
    std::string damaged = photo;
    damaged[i] ^= static_cast<char>(1U << (i % 8));
    absl::StatusOr<StoredContainer> stored =
        Recompress(damaged, /*dry_run=*/false);
    if (!stored.ok()) {
      EXPECT_THAT(stored, StatusIs(absl::StatusCode::kInvalidArgument)) << i;
      continue;
    }
    // The others are stored as they are.
    if (stored->stored_bytes < photo.size() * 8 / 10) ++stored_photos;
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored->id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == damaged) << i;
  }
  EXPECT_GT(stored_photos, kDirectories / 4);
}

absl::StatusOr<std::string> TestPhoto(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

// The ARW inside is an object of its own, which one beside the DNG shares. The
// DNG's own copy of the picture, which has less at the edges, is made from it.
TEST_F(RecompressPhotoTest, ADngIsStoredAsTheFileInside) {
  ASSERT_OK_AND_ASSIGN(std::string arw, TestPhoto("photo.arw"));
  ASSERT_OK_AND_ASSIGN(std::string dng, TestPhoto("photo.dng"));
  ASSERT_OK_AND_ASSIGN(StoredContainer original,
                       Recompress(arw, /*dry_run=*/false));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(dng, /*dry_run=*/false));
  const RawPhotoFacts &facts = stored.facts.photos;
  EXPECT_THAT(facts.originals, Eq(1U));
  EXPECT_THAT(facts.original_bytes, Eq(arw.size()));
  EXPECT_THAT(facts.tiled_pictures, Eq(1U));
  EXPECT_THAT(facts.pictures_of_original, Eq(1U));
  EXPECT_THAT(facts.made_tiles, Gt(4U));
  EXPECT_THAT(facts.kept_tiles, Eq(0U));
  EXPECT_THAT(stored.kept, IsSupersetOf(original.kept));
  EXPECT_THAT(stored.stored_bytes, Lt(original.stored_bytes * 105 / 100));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
  EXPECT_TRUE(all == dng);
  EXPECT_THAT(store_->Get(original.id), IsOk());
}

TEST_F(RecompressPhotoTest, ADngWithoutAnOriginalIsStoredInLess) {
  ASSERT_OK_AND_ASSIGN(std::string dng, TestPhoto("photo_alone.dng"));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(dng, /*dry_run=*/false));
  const RawPhotoFacts &facts = stored.facts.photos;
  EXPECT_THAT(facts.pictures, Eq(1U));
  EXPECT_THAT(facts.pictures_of_original, Eq(0U));
  EXPECT_THAT(facts.kept_tiles, Eq(0U));
  EXPECT_THAT(stored.stored_bytes, Lt(dng.size() * 95 / 100));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
  EXPECT_TRUE(all == dng);
}

// Whatever is damaged is stored as it is, and the rest as before.
TEST_F(RecompressPhotoTest, ADamagedDngComesBack) {
  ASSERT_OK_AND_ASSIGN(std::string dng, TestPhoto("photo.dng"));
  size_t kept_tiles = 0;
  size_t other_originals = 0;
  constexpr size_t kPlaces = 24;
  for (size_t i = 0; i < kPlaces; ++i) {
    std::string damaged = dng;
    damaged[dng.size() * (2 * i + 1) / (2 * kPlaces)] ^= '\x11';
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         Recompress(damaged, /*dry_run=*/false));
    kept_tiles += stored.facts.photos.kept_tiles;
    other_originals += stored.facts.photos.other_originals;
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == damaged) << i;
  }
  EXPECT_THAT(kept_tiles, Gt(0U));
  EXPECT_THAT(other_originals, Gt(0U));
}

// A DNG with `count` directories that all tell of `tile`, the only one of a
// picture of `width` by 64 samples, as one of `size` bytes.
std::string OneTileDng(size_t count, std::string_view tile, size_t size,
                       uint32_t width = 64) {
  constexpr size_t kDirectory = 2 + 9 * 12 + 4;
  auto place = static_cast<uint32_t>(kTiffHeaderBytes + count * kDirectory);
  std::string file = FakeTiffHeader(kTiffHeaderBytes);
  for (size_t i = 0; i < count; ++i) {
    bool is_last = i + 1 == count;
    file += FakeTiffDirectory(
        std::array{FakeTiffField{.tag = kTiffWidth, .value = width},
                   FakeTiffField{.tag = kTiffRows, .value = 64},
                   FakeTiffField{.tag = kTiffCompression, .value = kTiffJpeg},
                   FakeTiffField{.tag = kTiffPhotometric, .value = kTiffMosaic},
                   FakeTiffField{.tag = kTiffTileWidth, .value = 64},
                   FakeTiffField{.tag = kTiffTileRows, .value = 64},
                   FakeTiffField{.tag = kTiffTileOffsets, .value = place},
                   FakeTiffField{.tag = kTiffTileSizes,
                                 .value = static_cast<uint32_t>(size)},
                   FakeTiffField{.tag = kTiffSamplesPerPixel, .value = 1}},
        is_last ? 0 : static_cast<uint32_t>(file.size() + kDirectory));
  }
  file += tile;
  file.resize(place + size);
  return file;
}

// Of noise of 16 bits, which no record can have, or of soft light.
std::string TileOf(bool has_noise) {
  std::vector<uint16_t> samples = MakeSensorPicture({.width = 64, .rows = 64});
  std::mt19937 random(1);
  if (has_noise) {
    for (uint16_t &sample : samples) sample = random() & 0xFFFF;
  }
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 36, 0};
  for (int bits = 1; bits <= 16; ++bits) header.push_back(bits == 5 ? 17 : 0);
  for (uint8_t bits = 0; bits <= 16; ++bits) header.push_back(bits);
  // 64 rows of 64 samples of one component, and the scan.
  header.insert(header.end(),
                {0xFF, 0xC3, 0,    11, 16, 0, 64, 0, 64, 1, 0, 0x11,
                 0,    0xFF, 0xDA, 0,  8,  1, 0,  0, 1,  0, 0});
  absl::StatusOr<std::vector<uint8_t>> tile =
      WriteLosslessJpeg(header, samples, /*fills_with_ones=*/true);
  return tile.ok() ? std::string(tile->begin(), tile->end()) : "";
}

// A row of tiles is held in memory, so a file may not call all of it a tile.
TEST_F(RecompressPhotoTest, ATileIsNoLongerThanItsSamplesNeed) {
  std::string tile = TileOf(/*has_noise=*/false);
  EXPECT_THAT(Recompress(OneTileDng(1, tile, tile.size()), /*dry_run=*/true),
              IsOk());
  EXPECT_THAT(Recompress(OneTileDng(1, tile, 1 << 20), /*dry_run=*/true),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

class PlanRawPhotoTest : public testing::Test {
 protected:
  absl::StatusOr<RawPhotoFacts> Plan(std::string_view photo,
                                     uint64_t most_unpacked) {
    ASSIGN_OR_RETURN(std::unique_ptr<Scratch> scratch,
                     Scratch::Make(testing::TempDir(), most_unpacked));
    RawPhotoFacts facts;
    RETURN_IF_ERROR(PlanRawPhoto(
                        *InMemory(photo), *scratch,
                        [](std::span<const Content>) { return std::nullopt; },
                        facts)
                        .status());
    return facts;
  }
  // How many pictures were looked at in vain.
  absl::StatusOr<uint64_t> OtherPictures(std::string_view photo,
                                         uint64_t most_unpacked) {
    ASSIGN_OR_RETURN(RawPhotoFacts facts, Plan(photo, most_unpacked));
    return facts.other_pictures;
  }
};

TEST_F(PlanRawPhotoTest, APictureIsLookedAtOnce) {
  std::string tile = TileOf(/*has_noise=*/true);
  EXPECT_THAT(OtherPictures(OneTileDng(20, tile, tile.size()), 1 << 20),
              IsOkAndHolds(1U));
}

TEST_F(PlanRawPhotoTest, PicturesCountAsUnpacked) {
  std::string tile = TileOf(/*has_noise=*/true);
  std::string photo = OneTileDng(1, tile, tile.size());
  constexpr uint64_t kSize = 64 * 64 * 2;
  EXPECT_THAT(OtherPictures(photo, kSize), IsOkAndHolds(1U));
  EXPECT_THAT(OtherPictures(photo, kSize - 1), IsOkAndHolds(0U));
}

// The last 4 samples of each row are past the picture, and nobody knows them.
// So the tile is not made from samples, and nothing needs a record of these.
TEST_F(PlanRawPhotoTest, SamplesWithoutTilesAreNotStored) {
  std::string tile = TileOf(/*has_noise=*/false);
  ASSERT_OK_AND_ASSIGN(
      RawPhotoFacts facts,
      Plan(OneTileDng(1, tile, tile.size(), /*width=*/60), 1 << 20));
  EXPECT_THAT(facts.pictures, Eq(0U));
  EXPECT_THAT(facts.other_pictures, Eq(1U));
}

TEST_F(PlanRawPhotoTest, ARecordLongerThanItsPictureIsNoGain) {
  EXPECT_THAT(OtherPictures(FakeArw({.width = 2, .rows = 2000}), 1 << 20),
              IsOkAndHolds(1U));
}

TEST_F(RecompressPhotoTest, OthersAreRefused) {
  std::string photo = FakeArw(kSensor);
  // More bits than a sample may have.
  photo[1024 + 1] = '\x80';
  EXPECT_THAT(Recompress(photo, /*dry_run=*/false),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
