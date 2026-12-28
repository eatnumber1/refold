// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstdint>
#include <memory>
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
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_videos.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;

class RecompressJpegTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "jpeg"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes) {
    std::string path = root_ + "/file";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path, {.scratch = root_});
  }

  // Stores a file with so many pictures and reads it back.
  void StoreAndRead(std::string_view bytes, uint64_t pictures,
                    StoredContainer &stored) {
    ASSERT_OK_AND_ASSIGN(stored, Recompress(bytes));
    EXPECT_THAT(stored.facts.jpegs.pictures, Eq(pictures));
    EXPECT_THAT(stored.facts.jpegs.record_bytes,
                Lt(stored.facts.jpegs.scan_bytes * 8 / 10));
    EXPECT_THAT(stored.stored_bytes,
                Lt(bytes.size() - stored.facts.jpegs.scan_bytes / 5));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == bytes);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressJpegTest, APhotoIsStoredInLess) {
  StoredContainer stored;
  StoreAndRead(MakeJpeg({.width = 640, .height = 480}), 1, stored);
  EXPECT_THAT(stored.facts.jpegs.files, Eq(1U));
}

// They have many scans, of which each makes the picture finer.
// No proof: it is about files of the real library in a store on disk. What is
// proved of them is in jpeg_scans_test.cc.
TEST_F(RecompressJpegTest, SoIsAProgressiveOne) {
  StoredContainer stored;
  StoreAndRead(MakeJpeg({.width = 640, .height = 480, .is_progressive = true}),
               1, stored);
}

TEST_F(RecompressJpegTest, SoAreThoseInAZip) {
  std::string zip = Zip(
      std::array{
          ZippedFile{.name = "a.jpg",
                     .contents = MakeJpeg({.width = 640, .height = 480})},
          ZippedFile{
              .name = "b.jpg",
              .contents = MakeJpeg({.width = 640, .height = 480, .seed = 2})}},
      ZipProgram::kInfoZip, {"-X"});
  StoredContainer stored;
  StoreAndRead(zip, 2, stored);
  EXPECT_THAT(stored.facts.zips.archives, Eq(1U));
}

// As phones write it.
TEST_F(RecompressJpegTest, SoIsAPhotoWithAFilmBehindIt) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> film, ReadTestVideo("high.mkv"));
  StoredContainer stored;
  StoreAndRead(absl::StrCat(MakeJpeg({.width = 640, .height = 480}),
                            std::string(film.begin(), film.end())),
               1, stored);
  EXPECT_THAT(stored.facts.videos.slices, Eq(30U));
}

TEST_F(RecompressJpegTest, SoIsThatInACamerasOwnFile) {
  constexpr FakeSensor kSensor = {.width = 480, .rows = 320};
  StoredContainer stored;
  StoreAndRead(FakeArw(kSensor) + MakeJpeg({.width = 640, .height = 480}), 1,
               stored);
  EXPECT_THAT(stored.facts.photos.pictures, Eq(1U));
}

TEST_F(RecompressJpegTest, AnUpgradeFindsWhatIsStoredWhole) {
  std::string photo = MakeJpeg({.width = 640, .height = 480});
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(photo)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // The last refold that did not know of it looked here.
  ASSERT_THAT(store_->NoteTried(id, "contents", 15), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  EXPECT_THAT(saved, Gt(photo.size() / 5));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(photo));
}

// Reads would go through its record, for nothing.
TEST_F(RecompressJpegTest, APictureInAMuchLargerFileIsLeft) {
  std::string picture = MakeJpeg({.width = 64, .height = 64});
  EXPECT_THAT(Recompress(picture + std::string(3'000'000, 'a')),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
