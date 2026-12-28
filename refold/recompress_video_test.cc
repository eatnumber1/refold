// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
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
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/ingest.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "refold/testonly/test_videos.h"
#include "refold/transport_plan.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Le;
using ::testing::Lt;
using ::testing::SizeIs;

class RecompressVideoTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "video"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes,
                                             bool dry_run,
                                             std::optional<Mode> mode = {}) {
    std::string path = root_ + "/video";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(
        *store_, path, {.scratch = root_, .dry_run = dry_run, .mode = mode});
  }

  // How much less the deep archive takes for a file of so many slices.
  void TryDeep(std::string_view bytes, uint64_t slices, uint64_t &saved) {
    ASSERT_OK_AND_ASSIGN(StoredContainer normal,
                         Recompress(bytes, /*dry_run=*/true));
    ASSERT_OK_AND_ASSIGN(StoredContainer deep,
                         Recompress(bytes, /*dry_run=*/true, Mode::kDeep));
    EXPECT_THAT(deep.facts.videos.files, Eq(1U));
    EXPECT_THAT(deep.facts.videos.slices, Eq(slices));
    ASSERT_THAT(deep.stored_bytes, Le(normal.stored_bytes));
    saved = normal.stored_bytes - deep.stored_bytes;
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

  // Of all that the store was asked for.
  absl::Status UpgradeAll() {
    return Upgrade(
        *store_, AllCandidates(), {.scratch = root_, .apply = true},
        [](const ObjectId & /*id*/, const absl::StatusOr<Upgraded> &result) {
          return result.status();
        });
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

absl::StatusOr<std::string> Video(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> video, ReadTestVideo(name));
  return std::string(video.begin(), video.end());
}

// Of a single one the deep archive saves less than an upgrade asks for.
absl::StatusOr<std::string> LongVideo() {
  ASSIGN_OR_RETURN(std::string one, Video("high.264"));
  return absl::StrCat(one, one, one);
}

TEST_F(RecompressVideoTest, AVideoIsStoredInLess) {
  for (std::string_view name :
       {"high.264", "high.mkv", "high.flv", "h265_usual.265", "h265_usual.mkv",
        "h265_usual.mp4"}) {
    ASSERT_OK_AND_ASSIGN(std::string video, Video(name));
    StoreAndRead(video);
  }
}

TEST_F(RecompressVideoTest, SoIsOneInAZip) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  StoreAndRead(Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video}},
                   ZipProgram::kInfoZip, {"-X"}));
}

// Its headers take little room, and its video is found in it.
TEST_F(RecompressVideoTest, ATransportStreamIsStoredInLess) {
  ASSERT_OK_AND_ASSIGN(std::string alone, Video("high.264"));
  for (std::string_view name : {"high.ts", "high.m2ts"}) {
    ASSERT_OK_AND_ASSIGN(std::string video, Video(name));
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(video));
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         Recompress(video, /*dry_run=*/true));
    const TransportFacts &facts = stored.facts.transports;
    EXPECT_THAT(facts.files, Eq(1U));
    EXPECT_THAT(facts.record_bytes, Lt(facts.header_bytes / 4));
    EXPECT_THAT(stored.stored_bytes, Lt(video.size() - facts.header_bytes));
    uint64_t saved = 0;
    ASSERT_NO_FATAL_FAILURE(TryDeep(video, 30, saved));
    EXPECT_THAT(saved, Gt(0U));
  }
}

TEST_F(RecompressVideoTest, SoIsOneWithH265) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("h265_usual.ts"));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(video));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/true));
  EXPECT_THAT(stored.facts.transports.files, Eq(1U));
  EXPECT_THAT(stored.stored_bytes,
              Lt(video.size() - stored.facts.transports.header_bytes));
}

// Each has its own form: of a file with both, the one that saves more is taken.
TEST_F(RecompressVideoTest, AFileMayHaveBothFormats) {
  ASSERT_OK_AND_ASSIGN(std::string h264, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(std::string h265, Video("h265_usual.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer both,
                       Recompress(h264 + h265, /*dry_run=*/false));
  uint64_t least = UINT64_MAX;
  for (const std::string &alone : {h264, h265}) {
    ASSERT_OK_AND_ASSIGN(StoredContainer one,
                         Recompress(alone, /*dry_run=*/true));
    least = std::min(
        least, one.stored_bytes + h264.size() + h265.size() - alone.size());
  }
  // The table of the chunks is a little longer.
  EXPECT_THAT(both.stored_bytes, Lt(least + 200));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(both.id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(h264 + h265));
}

TEST_F(RecompressVideoTest, SoIsAProgramStream) {
  for (std::string_view name : {"high.vob", "high.mpg"}) {
    ASSERT_OK_AND_ASSIGN(std::string video, Video(name));
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(video));
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         Recompress(video, /*dry_run=*/true));
    const TransportFacts &facts = stored.facts.program_streams;
    EXPECT_THAT(facts.files, Eq(1U));
    EXPECT_THAT(facts.record_bytes, Lt(facts.header_bytes));
    EXPECT_THAT(stored.stored_bytes, Lt(video.size() - facts.header_bytes));
  }
}

// As another camera's, or another file's behind it.
TEST_F(RecompressVideoTest, SoIsAnyOtherVideoInAProgramStream) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.vob"));
  ASSERT_OK_AND_ASSIGN(std::string other, Video("high.mkv"));
  video += other;
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  EXPECT_THAT(stored.facts.program_streams.files, Eq(1U));
  EXPECT_THAT(stored.facts.videos.slices, Eq(60U));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(video));
}

// What is not H.264 may have much that is the same, as the video of a DVD that
// is filled up to an even size.
TEST_F(RecompressVideoTest, OtherStreamsArePacked) {
  constexpr std::string_view kHeader("\0\0\1\xE0\7\xEC\x81\0\0", 9);
  std::string pack("\0\0\1\xBA\x44\0\4\0\4\1\1\x89\xC3\xF8", 14);
  std::string video;
  for (size_t i = 0; i < 100; ++i) {
    video += pack;
    video += kHeader;
    video.append(0x7EC - 3, '\0');
  }
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  EXPECT_THAT(stored.facts.program_streams.files, Eq(1U));
  EXPECT_THAT(stored.stored_bytes, Lt(1000U));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(video));
}

// Then only its headers take less, as with video of MPEG-2.
TEST_F(RecompressVideoTest, SoIsATransportStreamWithoutH264) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.m2ts"));
  // Without its parameters no slice can be read.
  constexpr std::string_view kParameters("\0\0\1\x67", 4);
  for (size_t at = video.find(kParameters); at != std::string::npos;
       at = video.find(kParameters, at)) {
    video[at + 3] = '\x0C';
  }
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  EXPECT_THAT(stored.facts.videos.files, Eq(0U));
  const TransportFacts &facts = stored.facts.transports;
  EXPECT_THAT(stored.stored_bytes, Lt(video.size() - facts.header_bytes / 2));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                       store_->Get(stored.id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(video));
}

TEST_F(RecompressVideoTest, TheDeepArchiveTakesLess) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  std::string zip =
      Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video}},
          ZipProgram::kInfoZip, {"-X"});
  for (std::string_view bytes : {video, zip}) {
    uint64_t saved = 0;
    ASSERT_NO_FATAL_FAILURE(TryDeep(bytes, 30, saved));
    EXPECT_THAT(saved, Gt(0U));
  }
}

TEST_F(RecompressVideoTest, SoItDoesInARar) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  std::string path = root_ + "/a.rar";
  ASSERT_THAT(
      bedrock::WriteStringToFile(
          path, Rar(std::array{RarredFile{.name = "a.mkv", .contents = video}},
                    /*format=*/5)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      StoredRar normal,
      RecompressRar(*store_, path, {.scratch = root_, .dry_run = true}));
  ASSERT_OK_AND_ASSIGN(
      StoredRar deep,
      RecompressRar(*store_, path,
                    {.scratch = root_, .dry_run = true, .mode = Mode::kDeep}));
  EXPECT_THAT(deep.facts.videos.slices, Eq(30U));
  EXPECT_THAT(deep.stored_bytes, Lt(normal.stored_bytes));
}

// Its model does not know streams that may have blocks without a transform.
TEST_F(RecompressVideoTest, TheDeepArchiveTakesTheNormalFormIfThatIsLess) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("lossless"));
  uint64_t saved = 0;
  ASSERT_NO_FATAL_FAILURE(TryDeep(video, 30, saved));
  EXPECT_THAT(saved, Eq(0U));
}

TEST_F(RecompressVideoTest, TheDeepArchiveStoresWhatItTried) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer tried,
                       Recompress(video, /*dry_run=*/true, Mode::kDeep));
  // A second time without a mode, which leaves it as it is.
  for (std::optional<Mode> mode : {std::optional(Mode::kDeep), {}}) {
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         Recompress(video, /*dry_run=*/false, mode));
    EXPECT_THAT(stored.stored_bytes, Eq(tried.stored_bytes));
    EXPECT_THAT(store_->ModeOf(stored.id), IsOkAndHolds(Mode::kDeep));
    EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == video);
  }
}

TEST_F(RecompressVideoTest, WhatIsThereAsNormalGetsANormalForm) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer normal,
                       Recompress(video, /*dry_run=*/false));
  ASSERT_OK_AND_ASSIGN(StoredContainer again,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  EXPECT_THAT(again.stored_bytes, Eq(normal.stored_bytes));
  EXPECT_THAT(store_->ModeOf(normal.id), IsOkAndHolds(Mode::kNormal));
  EXPECT_THAT(store_->IsDeep(normal.id), IsOkAndHolds(false));
}

TEST_F(RecompressVideoTest, WhatSomethingNormalIsMadeFromGetsANormalForm) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.264"));
  std::string zip =
      Zip(std::array{ZippedFile{.name = "a.264", .contents = video}},
          ZipProgram::kInfoZip, {"-X"});
  ASSERT_OK_AND_ASSIGN(StoredContainer normal,
                       Recompress(zip, /*dry_run=*/false));
  ASSERT_OK_AND_ASSIGN(StoredContainer inner,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  EXPECT_THAT(store_->ModeOf(inner.id), IsOkAndHolds(Mode::kDeep));
  EXPECT_THAT(store_->IsDeep(inner.id), IsOkAndHolds(false));
  EXPECT_THAT(store_->IsDeep(normal.id), IsOkAndHolds(false));
}

TEST_F(RecompressVideoTest, ANormalFileLeavesTheFormOfTheDeepArchive) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer deep,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  ASSERT_OK_AND_ASSIGN(StoredContainer normal,
                       Recompress(video, /*dry_run=*/false, Mode::kNormal));
  EXPECT_THAT(normal.stored_bytes, Gt(deep.stored_bytes));
  EXPECT_THAT(store_->ModeOf(normal.id), IsOkAndHolds(Mode::kNormal));
  EXPECT_THAT(store_->IsDeep(normal.id), IsOkAndHolds(false));
}

TEST_F(RecompressVideoTest, ARarIsStoredInTheDeepArchive) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  std::string path = root_ + "/a.rar";
  ASSERT_THAT(
      bedrock::WriteStringToFile(
          path, Rar(std::array{RarredFile{.name = "a.mkv", .contents = video}},
                    /*format=*/5)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      StoredRar stored,
      RecompressRar(*store_, path, {.scratch = root_, .mode = Mode::kDeep}));
  ASSERT_THAT(stored.volumes, SizeIs(1));
  const ObjectId &id = stored.volumes[0].id;
  EXPECT_THAT(store_->ModeOf(id), IsOkAndHolds(Mode::kDeep));
  EXPECT_THAT(store_->IsDeep(id), IsOkAndHolds(true));
}

TEST_F(RecompressVideoTest, AnUpgradeMovesAVideoBothWays) {
  ASSERT_OK_AND_ASSIGN(std::string video, LongVideo());
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  // Without a mode asked for it is left normal.
  for (std::optional<Mode> mode :
       {std::optional<Mode>(), std::optional(Mode::kDeep),
        std::optional(Mode::kNormal)}) {
    UpgradeOptions options = {
        .scratch = root_, .apply = true, .roots = {stored.id}};
    if (mode.has_value()) {
      ASSERT_THAT(store_->SetMode(stored.id, *mode), IsOk());
      options.modes = {{stored.id, *mode}};
    }
    ASSERT_THAT(Upgrade(*store_, AllCandidates(), options,
                        [](const ObjectId & /*id*/,
                           const absl::StatusOr<Upgraded> &result) {
                          return result.status();
                        }),
                IsOk());
    EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(mode == Mode::kDeep));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == video);
  }
}

TEST_F(RecompressVideoTest, WhatLeftTheDeepArchiveGetsBackByAnUpgrade) {
  ASSERT_OK_AND_ASSIGN(std::string video, LongVideo());
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  ASSERT_THAT(UpgradeAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(stored,
                       Recompress(video, /*dry_run=*/false, Mode::kNormal));
  ASSERT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(false));
  ASSERT_THAT(store_->SetMode(stored.id, Mode::kDeep), IsOk());
  ASSERT_THAT(UpgradeAll(), IsOk());
  EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
}

TEST_F(RecompressVideoTest, WhatWasUndoneIsNotTakenAgain) {
  ASSERT_OK_AND_ASSIGN(std::string video, LongVideo());
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  ASSERT_THAT(store_->SetMode(stored.id, Mode::kDeep), IsOk());
  ASSERT_THAT(UpgradeAll(), IsOk());
  ASSERT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
  ASSERT_THAT(store_->Undo(stored.id), IsOk());
  ASSERT_THAT(UpgradeAll(), IsOk());
  EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(false));
}

TEST_F(RecompressVideoTest, ATreeThatIsNormalDoesNotTakeADeepForm) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer deep,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  ASSERT_THAT(store_->IsDeep(deep.id), IsOkAndHolds(true));
  std::string tree = root_ + "/tree";
  ASSERT_THAT(bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, tree, 0755),
              IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/a.mkv", video), IsOk());
  std::string zip = root_ + "/a.zip";
  ASSERT_THAT(
      bedrock::WriteStringToFile(
          zip, Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video}},
                   ZipProgram::kInfoZip, {"-X"})),
      IsOk());
  for (std::optional<Mode> mode : {std::optional(Mode::kDeep), {}}) {
    ASSERT_THAT(
        IngestTree(
            *store_, tree,
            {.store_path = root_ + "/store", .archives = {zip}, .mode = mode}),
        IsOk());
    EXPECT_THAT(store_->IsDeep(deep.id), IsOkAndHolds(mode == Mode::kDeep));
  }
}

// The file itself has no form in the store: only what it would be made from.
TEST_F(RecompressVideoTest, ATreeThatIsNormalIsNotMadeFromADeepArchive) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  std::string text;
  for (int i = 0; i < 400; ++i) {
    absl::StrAppend(&text, "Line ", i, " has ", i * i % 1000, " of them.\n");
  }
  std::string inner =
      Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video},
                     ZippedFile{.name = "b", .contents = text},
                     ZippedFile{.name = "c", .contents = text + "more"}},
          ZipProgram::kInfoZip, {"-X"});
  std::string outer =
      Zip(std::array{ZippedFile{.name = "in.zip", .contents = inner}},
          ZipProgram::kInfoZip, {"-X"});
  const std::string kTree = root_ + "/tree";
  ASSERT_THAT(bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, kTree, 0755),
              IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kTree + "/b", text), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(text)));
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/inner.zip", inner), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/outer.zip", outer), IsOk());
  for (std::string_view name : {"inner", "outer"}) {
    std::string path = absl::StrCat(root_, "/store_of_", name);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(path, AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer deep,
        RecompressContainer(*store, root_ + "/inner.zip",
                            {.scratch = root_, .mode = Mode::kDeep}));
    ASSERT_THAT(store->IsDeep(deep.id), IsOkAndHolds(true));
    ASSERT_THAT(store->FindRecipe(id), IsOkAndHolds(Eq(std::nullopt)));
    ASSERT_THAT(
        IngestTree(*store, kTree,
                   {.store_path = path,
                    .archives = {absl::StrCat(root_, "/", name, ".zip")}}),
        IsOk());
    EXPECT_THAT(store->IsDeep(id), IsOkAndHolds(false)) << name;
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store->Get(id));
    EXPECT_THAT(ReadAll(*read), IsOkAndHolds(text));
  }
}

// Whichever of the recipes under a file it is, and whatever deep forms are
// beside it.
TEST_F(RecompressVideoTest, ADeepTreeStoresWhatADamagedRecipeMakes) {
  std::string text;
  for (int i = 0; i < 400; ++i) {
    absl::StrAppend(&text, "Line ", i, " has ", i * i % 1000, " of them.\n");
  }
  auto zip = [](const std::string &name, const std::string &contents) {
    return Zip(std::array{ZippedFile{.name = name, .contents = contents},
                          ZippedFile{.name = "z", .contents = contents + "z"}},
               ZipProgram::kInfoZip, {"-X"});
  };
  std::string inner = zip("in.zip", zip("b", text));
  ASSERT_THAT(
      bedrock::WriteStringToFile(root_ + "/outer.zip", zip("inner.zip", inner)),
      IsOk());
  const std::string kTree = root_ + "/tree";
  ASSERT_THAT(bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, kTree, 0755),
              IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kTree + "/in.zip", inner), IsOk());
  ASSERT_OK_AND_ASSIGN(StoredContainer deep,
                       Recompress(inner, /*dry_run=*/false, Mode::kDeep));
  ASSERT_THAT(store_->IsDeep(deep.id), IsOkAndHolds(true));
  std::vector<ObjectId> made = {deep.id};
  for (size_t i = 0; i < made.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                         store_->FindRecipe(made[i]));
    ASSERT_TRUE(recipe.has_value());
    for (const ObjectId &input : recipe->inputs) {
      ASSERT_OK_AND_ASSIGN(std::optional<Recipe> below,
                           store_->FindRecipe(input));
      if (below.has_value()) made.push_back(input);
    }
  }
  ASSERT_THAT(made.size(), Gt(3U));
  for (size_t i = 0; i < made.size(); ++i) {
    std::string path = absl::StrCat(root_, "/store", i);
    std::filesystem::copy(root_ + "/store", path,
                          std::filesystem::copy_options::recursive);
    std::string hex = made[i].Hex();
    ASSERT_THAT(bedrock::WriteStringToFile(
                    absl::StrCat(path, "/recipes/", hex.substr(0, 2), "/",
                                 hex.substr(2)),
                    "damaged"),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(path, AllFunctions(root_)));
    EXPECT_THAT(IngestTree(*store, kTree,
                           {.store_path = path,
                            .archives = {root_ + "/outer.zip"},
                            .mode = Mode::kDeep})
                    .status(),
                IsOk())
        << i;
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read,
                         store->Get(deep.id));
    EXPECT_THAT(ReadAll(*read), IsOkAndHolds(inner)) << i;
  }
}

TEST_F(RecompressVideoTest, WhatWasRefusedADeepFormIsTriedOnceItMayHaveOne) {
  ASSERT_OK_AND_ASSIGN(std::string video, LongVideo());
  std::string zip =
      Zip(std::array{ZippedFile{.name = "a.264", .contents = video}},
          ZipProgram::kInfoZip, {"-X", "-0"});
  ASSERT_OK_AND_ASSIGN(ObjectId deep, store_->Put(*InMemory(zip)));
  ASSERT_THAT(store_->AddRoot(deep, /*is_manifest=*/false, Mode::kDeep),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(video)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  ASSERT_THAT(UpgradeAll(), IsOk());
  ASSERT_THAT(store_->IsMadeDeep(id), IsOkAndHolds(false));
  ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  ASSERT_THAT(UpgradeAll(), IsOk());
  EXPECT_THAT(store_->IsMadeDeep(id), IsOkAndHolds(true));
}

TEST_F(RecompressVideoTest, TheVolumesOfASetArePlannedAlike) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  std::vector<std::string> volumes =
      RarVolumes(std::array{RarredFile{.name = "a.mkv", .contents = video}},
                 /*format=*/5, 12'000);
  ASSERT_THAT(volumes, SizeIs(3));
  using Modes = std::vector<std::optional<Mode>>;
  struct Case {
    // Which volumes are roots before, and which modes they have then.
    Modes before;
    std::optional<Mode> mode;
    Modes after;
    bool is_deep;
  };
  constexpr Mode kNormal = Mode::kNormal;
  constexpr Mode kDeep = Mode::kDeep;
  for (const Case &one : std::vector<Case>{
           {{{}, {}, {}}, {}, {kNormal, kNormal, kNormal}, false},
           {{{}, {}, {}}, kDeep, {kDeep, kDeep, kDeep}, true},
           {{{}, {}, kNormal}, kDeep, {kDeep, kDeep, kNormal}, false},
           {{{}, kDeep, {}}, kDeep, {kDeep, kDeep, kDeep}, true},
           {{kDeep, {}, {}}, {}, {kDeep, kNormal, kNormal}, false},
           {{kDeep, kDeep, kDeep}, {}, {kDeep, kDeep, kDeep}, true},
           {{kDeep, kDeep, kDeep},
            kNormal,
            {kNormal, kNormal, kNormal},
            false}}) {
    ASSERT_OK_AND_ASSIGN(
        std::string directory,
        bedrock::MakeTempDirectory(testing::TempDir(), "volumes"));
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<Store> store,
        Store::Open(directory + "/store", AllFunctions(directory)));
    for (size_t i = 0; i < volumes.size(); ++i) {
      ASSERT_THAT(
          bedrock::WriteStringToFile(
              absl::StrCat(directory, "/a.part", i + 1, ".rar"), volumes[i]),
          IsOk());
      if (!one.before[i].has_value()) continue;
      ASSERT_OK_AND_ASSIGN(ObjectId id, store->Put(*InMemory(volumes[i])));
      ASSERT_THAT(store->AddRoot(id, /*is_manifest=*/false, one.before[i]),
                  IsOk());
    }
    uint64_t planned = 0;
    for (bool dry_run : {true, false}) {
      ASSERT_OK_AND_ASSIGN(
          StoredRar stored,
          RecompressRar(
              *store, directory + "/a.part1.rar",
              {.scratch = directory, .dry_run = dry_run, .mode = one.mode}));
      ASSERT_THAT(stored.volumes, SizeIs(3));
      if (dry_run) {
        planned = stored.stored_bytes;
        continue;
      }
      // A dry run in this mode does not ask what the store has.
      if (one.mode != kDeep) EXPECT_THAT(stored.stored_bytes, Eq(planned));
      ASSERT_OK_AND_ASSIGN(std::vector<ObjectId> all, store->List());
      bool has_deep = false;
      for (const ObjectId &id : all) {
        ASSERT_OK_AND_ASSIGN(bool is_made_deep, store->IsMadeDeep(id));
        has_deep = has_deep || is_made_deep;
      }
      EXPECT_THAT(has_deep, Eq(one.is_deep));
      for (size_t i = 0; i < 3; ++i) {
        EXPECT_THAT(store->ModeOf(stored.volumes[i].id),
                    IsOkAndHolds(*one.after[i]));
      }
    }
  }
}

TEST_F(RecompressVideoTest, ADiscIsStoredInTheDeepArchive) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.264"));
  video.resize((video.size() + 2047) / 2048 * 2048);
  ASSERT_THAT(
      bedrock::WriteStringToFile(root_ + "/a.bin", MakeMode1Image(video)),
      IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/a.cue", R"(
FILE "a.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
)"),
              IsOk());
  for (Mode mode : {Mode::kDeep, Mode::kNormal}) {
    ASSERT_OK_AND_ASSIGN(StoredDisc disc,
                         RecompressDisc(*store_, root_ + "/a.cue",
                                        {.scratch = root_, .mode = mode}));
    ASSERT_THAT(disc.files, SizeIs(2));
    EXPECT_THAT(store_->ModeOf(disc.files[1].id), IsOkAndHolds(mode));
    EXPECT_THAT(store_->IsDeep(disc.files[1].id),
                IsOkAndHolds(mode == Mode::kDeep));
  }
}

TEST_F(RecompressVideoTest, ADiscThatIsThereKeepsItsKindOfForm) {
  for (Mode mode : {Mode::kNormal, Mode::kDeep}) {
    std::string text;
    while (text.size() < 20 * 2048) {
      absl::StrAppend(&text, (mode == Mode::kDeep ? "deep" : "normal"), " ",
                      text.size(), " of them.\n");
    }
    text.resize(20 * 2048);
    ASSERT_THAT(
        bedrock::WriteStringToFile(root_ + "/a.bin", MakeMode1Image(text)),
        IsOk());
    ASSERT_THAT(
        bedrock::WriteStringToFile(
            root_ + "/a.cue",
            absl::StrCat("REM ", (mode == Mode::kDeep ? "deep" : "normal"), R"(
FILE "a.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
)")),
        IsOk());
    ASSERT_OK_AND_ASSIGN(StoredDisc first,
                         RecompressDisc(*store_, root_ + "/a.cue",
                                        {.scratch = root_, .mode = mode}));
    // Deep is asked for where it cannot be, and nothing where it is.
    std::optional<Mode> asked;
    if (mode == Mode::kNormal) asked = Mode::kDeep;
    ASSERT_OK_AND_ASSIGN(StoredDisc again,
                         RecompressDisc(*store_, root_ + "/a.cue",
                                        {.scratch = root_, .mode = asked}));
    EXPECT_THAT(again.stored_bytes, Eq(first.stored_bytes));
    EXPECT_THAT(store_->IsDeep(again.files[1].id),
                IsOkAndHolds(mode == Mode::kDeep));
  }
}

TEST_F(RecompressVideoTest, WhatAStoppedRunLeftGetsANormalForm) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false, Mode::kDeep));
  // It was stopped before it said that the store was asked for this.
  ASSERT_THAT(store_->RemoveRoot(stored.id), IsOk());
  ASSERT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
  ASSERT_THAT(Recompress(video, /*dry_run=*/false), IsOk());
  EXPECT_THAT(store_->ModeOf(stored.id), IsOkAndHolds(Mode::kNormal));
  EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(false));
}

TEST_F(RecompressVideoTest, WhatIsStoredIsReadAtAConstantCost) {
  ASSERT_OK_AND_ASSIGN(std::string video, Video("high.mkv"));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(video, /*dry_run=*/false));
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                       store_->FindRecipe(stored.id));
  ASSERT_TRUE(recipe.has_value());
  EXPECT_THAT(recipe->function, Eq("h264-pack"));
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
