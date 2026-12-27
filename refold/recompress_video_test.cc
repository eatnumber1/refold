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
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Lt;

class RecompressVideoTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "video"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes,
                                             bool dry_run) {
    std::string path = root_ + "/video";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path,
                               {.scratch = root_, .dry_run = dry_run});
  }

  // Stores `bytes`, which have the 30 slices of a video, and reads them back.
  void StoreAndRead(std::string_view bytes) {
    ASSERT_OK_AND_ASSIGN(StoredContainer tried,
                         Recompress(bytes, /*dry_run=*/true));
    EXPECT_THAT(store_->Get(tried.id), StatusIs(absl::StatusCode::kNotFound));
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         Recompress(bytes, /*dry_run=*/false));
    EXPECT_THAT(stored.stored_bytes, Eq(tried.stored_bytes));
    EXPECT_THAT(stored.stored_bytes, Lt(bytes.size()));
    EXPECT_THAT(stored.facts.videos.files, Eq(1U));
    EXPECT_THAT(stored.facts.videos.slices, Eq(30U));
    EXPECT_THAT(stored.facts.videos.record_bytes,
                Lt(stored.facts.videos.slice_bytes));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == bytes);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

absl::StatusOr<std::string> Video(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  return std::string(video.begin(), video.end());
}

TEST_F(RecompressVideoTest, AVideoIsStoredInLess) {
  for (std::string_view name : {"high.264", "high.mkv", "high.flv"}) {
    ASSERT_OK_AND_ASSIGN(std::string video, Video(name));
    StoreAndRead(video);
  }
}

TEST_F(RecompressVideoTest, SoIsOneInAZip) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  StoreAndRead(Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video}},
                   ZipProgram::kInfoZip, {"-X"}));
}

TEST_F(RecompressVideoTest, OthersAreRefused) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("cavlc"));
  for (std::string_view bytes :
       {std::string_view("no video"), std::string_view(video)}) {
    EXPECT_THAT(Recompress(bytes, /*dry_run=*/false),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace refold
