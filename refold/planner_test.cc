// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/planner.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/disc_functions.h"
#include "refold/functions.h"
#include "refold/join_function.h"
#include "refold/opened_objects.h"
#include "refold/store.h"
#include "refold/testonly/file_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Optional;
using ::testing::SizeIs;

constexpr size_t kSectors = 100;

// The CHD of an image that is one audio track.
absl::StatusOr<std::string> ChdOf(const std::string &image) {
  MemoryBytes bytes(image);
  BytesSource source(bytes);
  const std::vector<ChdTrack> kTracks = {{.type = CdSheet::TrackType::kAudio,
                                          .sector_bytes = 2352,
                                          .sectors = kSectors}};
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  RETURN_IF_ERROR(
      WriteChd(kTracks, source, /*subchannel=*/nullptr, out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> chd, BytesOf(out));
  return ReadAll(*chd);
}

class PlannerTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string root, bedrock::MakeTempDirectory(
                                               testing::TempDir(), "refold"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root + "/store", AllFunctions(root)));
    for (int i = 0; image_.size() < kSectors * 2352; ++i) {
      absl::StrAppend(&image_, i);
    }
    image_.resize(kSectors * 2352);
    ASSERT_OK_AND_ASSIGN(std::string chd, ChdOf(image_));
    ASSERT_OK_AND_ASSIGN(chd_, store_->Put(*InMemory(chd)));
  }

  // The piece that the CHD has at `offset` of its image.
  PlannedPiece InChd(uint64_t offset, uint64_t size) const {
    return {.size = size,
            .making = Making{.function = chd_image_.get(),
                             .parameters = ChdImageParameters(offset, size),
                             .inputs = {chd_}}};
  }

  // A file that is there until the test ends.
  const Bytes &File(std::string_view text) {
    return files_.Add(InMemory(text));
  }

  std::string image_;
  const std::unique_ptr<const Function> chd_image_ = ChdImageFunction();
  OpenedObjects files_;
  ObjectId chd_;
  std::unique_ptr<Store> store_;
};

TEST_F(PlannerTest, FilesOfPiecesOfTwoKindsShareOneObject) {
  std::string first = absl::StrCat("header", image_.substr(0, 5000), "tail");
  std::string second = absl::StrCat(image_.substr(5000), "end");
  Planner planner(*store_);
  const std::vector<PlannedPiece> kFirst = {
      {.size = 6, .making = std::nullopt},
      InChd(0, 5000),
      {.size = 4, .making = std::nullopt}};
  const std::vector<PlannedPiece> kSecond = {
      InChd(5000, image_.size() - 5000), {.size = 3, .making = std::nullopt}};
  ASSERT_OK_AND_ASSIGN(ObjectId a, planner.Add(File(first), kFirst));
  ASSERT_OK_AND_ASSIGN(ObjectId b, planner.Add(File(second), kSecond));
  EXPECT_THAT(store_->FindRecipe(a), IsOkAndHolds(std::nullopt));
  ASSERT_THAT(planner.Commit(), IsOk());

  EXPECT_THAT(store_->IsStored(a), IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, store_->Get(a));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(first));
  // Across the raw header, the CHD's stretch and the raw end.
  EXPECT_THAT(ReadText(*bytes, 4, 10), IsOkAndHolds(first.substr(4, 10)));
  EXPECT_THAT(ReadText(*bytes, 5000, 9), IsOkAndHolds(first.substr(5000, 9)));
  EXPECT_THAT(ReadText(*bytes, 3, 5006), IsOkAndHolds(first.substr(3, 5006)));
  ASSERT_OK_AND_ASSIGN(bytes, store_->Get(b));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(second));
}

TEST_F(PlannerTest, AFileOfOnePieceIsThatPiece) {
  Planner planner(*store_);
  ASSERT_OK_AND_ASSIGN(
      ObjectId image,
      planner.Add(File(image_), std::vector{InChd(0, image_.size())}));
  ASSERT_OK_AND_ASSIGN(
      ObjectId raw,
      planner.Add(File("abc"), std::vector<PlannedPiece>{
                                   {.size = 3, .making = std::nullopt}}));
  ASSERT_THAT(planner.Commit(), IsOk());
  EXPECT_THAT(
      store_->FindRecipe(image),
      IsOkAndHolds(Optional(Field(&Recipe::inputs, ElementsAre(chd_)))));
  EXPECT_THAT(store_->FindRecipe(raw), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(store_->IsStored(raw), IsOkAndHolds(true));
}

TEST_F(PlannerTest, AnEmptyFileIsAJoinOfNothing) {
  Planner planner(*store_);
  ASSERT_OK_AND_ASSIGN(ObjectId id, planner.Add(File(""), {}));
  ASSERT_THAT(planner.Commit(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, store_->Get(id));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(""));
}

TEST_F(PlannerTest, TheSameFileTwiceIsPlannedOnce) {
  Planner planner(*store_);
  for (int i = 0; i < 2; ++i) {
    ASSERT_THAT(planner.Add(File(image_),
                            std::vector{InChd(0, 1000),
                                        InChd(1000, image_.size() - 1000)}),
                IsOk());
  }
  ASSERT_THAT(planner.Commit(), IsOk());
  // The CHD, two pieces and the image.
  EXPECT_THAT(store_->List(), IsOkAndHolds(SizeIs(4)));
}

TEST_F(PlannerTest, RefusesPiecesThatDoNotCoverTheFile) {
  Planner planner(*store_);
  for (uint64_t size : std::vector<uint64_t>{0, 2, 4}) {
    EXPECT_THAT(planner.Add(File("abc"),
                            std::vector<PlannedPiece>{
                                {.size = size, .making = std::nullopt}}),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST_F(PlannerTest, AFileThatCannotBeReadLeavesThePlanAsItWas) {
  std::string file = image_.substr(0, 1000);
  Planner planner(*store_);
  EXPECT_THAT(planner.Add(MemoryBytes(file, /*bad=*/900),
                          std::vector{InChd(0, 500), InChd(500, 500)}),
              StatusIs(absl::StatusCode::kUnavailable));
  ASSERT_THAT(planner.Commit(), IsOk());
  EXPECT_THAT(store_->List(), IsOkAndHolds(ElementsAre(chd_)));
}

TEST(TryPiecesTest, ComparesWhatIsMade) {
  ObjectId id = {.hash = {1}};
  std::unique_ptr<const Function> join = JoinFunction();
  Making making = {.function = join.get(), .parameters = "", .inputs = {id}};
  const std::vector<PlannedPiece> kPieces = {{.size = 3, .making = {}},
                                             {.size = 4, .making = making}};
  std::unique_ptr<const Bytes> file = InMemory("rawmade");
  std::unique_ptr<const Bytes> made = InMemory("made");
  std::unique_ptr<const Bytes> wrong = InMemory("mode");
  std::unique_ptr<const Bytes> longer = InMemory("made!");
  EXPECT_THAT(TryPieces(*file, kPieces, {{id, made.get()}}), IsOkAndHolds(4));
  EXPECT_THAT(TryPieces(*file, kPieces, {{id, wrong.get()}}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(TryPieces(*file, kPieces, {{id, longer.get()}}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(TryPieces(*file, kPieces, {}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(TryPieces(*InMemory("rawmade+"), kPieces, {{id, made.get()}}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // The file itself cannot be read.
  EXPECT_THAT(
      TryPieces(MemoryBytes("rawmade", /*bad=*/5), kPieces, {{id, made.get()}}),
      StatusIs(absl::StatusCode::kUnavailable));
}

TEST_F(PlannerTest, TakesNoneOfAPlanWithAWrongPiece) {
  Planner planner(*store_);
  ASSERT_THAT(
      planner.Add(File(image_.substr(0, 1000)), std::vector{InChd(0, 1000)}),
      IsOk());
  ASSERT_THAT(planner.Add(File(image_.substr(0, 1000) + "x"),
                          std::vector{InChd(0, 1001)}),
              IsOk());
  EXPECT_THAT(planner.Commit(), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->List(), IsOkAndHolds(ElementsAre(chd_)));
  // The next plan begins afresh.
  EXPECT_THAT(planner.Commit(), IsOk());
}

}  // namespace
}  // namespace refold
