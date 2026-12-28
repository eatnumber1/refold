// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/recompress.h"

#include <algorithm>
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
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::string_view kDiscs = "refold/testonly/discs/";

class RecompressTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "recompress"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
    ASSERT_THAT(bedrock::syscalls::mkdir(root_ + "/disc", 0700), IsOk());
  }

  void Write(std::string_view name, std::string_view content) {
    ASSERT_THAT(bedrock::WriteStringToFile(absl::StrCat(root_, "/disc/", name),
                                           content),
                IsOk());
  }
  // A copy of a generated file, or of its first bytes.
  void Copy(std::string_view name, size_t size = std::string::npos) {
    ASSERT_OK_AND_ASSIGN(std::string content,
                         bedrock::ReadFileToString(absl::StrCat(kDiscs, name)));
    Write(name, std::string_view(content).substr(0, size));
  }

  absl::StatusOr<StoredDisc> Recompress(std::string_view sheet,
                                        bool dry_run = false) {
    return RecompressDisc(*store_, absl::StrCat(root_, "/disc/", sheet),
                          {.scratch = root_, .dry_run = dry_run});
  }

  // Every file is what the store gives for its id.
  void ExpectWhole(const StoredDisc &disc) {
    for (const StoredFile &file : disc.files) {
      ASSERT_OK_AND_ASSIGN(
          std::string original,
          bedrock::ReadFileToString(absl::StrCat(root_, "/disc/", file.name)));
      EXPECT_EQ(file.size, original.size());
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                           store_->Get(file.id));
      ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*bytes));
      EXPECT_TRUE(read == original) << file.name;
      EXPECT_THAT(store_->Verify(file.id), IsOk());
    }
  }

  // Of all that the store has.
  absl::StatusOr<uint64_t> StoredBytes() {
    uint64_t bytes = 0;
    ASSIGN_OR_RETURN(std::vector<ObjectId> ids, store_->List());
    for (const ObjectId &id : ids) {
      ASSIGN_OR_RETURN(bool is_stored, store_->IsStored(id));
      if (!is_stored) continue;
      ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> object, store_->Get(id));
      bytes += object->size();
    }
    return bytes;
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

std::vector<std::string> NamesOf(const StoredDisc &disc) {
  std::vector<std::string> names;
  for (const StoredFile &file : disc.files) names.push_back(file.name);
  return names;
}

std::string Noise(size_t size) {
  std::mt19937 random(3);
  std::string noise(size, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

TEST_F(RecompressTest, EachKindOfDiscComesBackFromFewerBytes) {
  const std::vector<std::vector<std::string>> kSets = {
      {"full.cue", "full.bin"},
      {"gaps.cue", "gaps_1.bin", "gaps_2.bin"},
      {"waves.cue", "waves_1.iso", "waves_2.wav", "waves_3.wav"},
      {"gd.gdi", "gd_1.bin", "gd_2.raw", "gd_3.bin", "gd_4.raw", "gd_5.bin"},
      {"clone.ccd", "clone.img", "clone.sub"}};
  for (const std::vector<std::string> &names : kSets) {
    for (const std::string &name : names) {
      ASSERT_NO_FATAL_FAILURE(Copy(name));
    }
    ASSERT_OK_AND_ASSIGN(uint64_t before, StoredBytes());
    ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress(names[0]));
    EXPECT_THAT(StoredBytes(), IsOkAndHolds(before + disc.stored_bytes));
    EXPECT_EQ(NamesOf(disc), names);
    EXPECT_THAT(disc.missing, IsEmpty());
    ExpectWhole(disc);
    uint64_t size = 0;
    for (const StoredFile &file : disc.files) {
      size += file.size;
      EXPECT_THAT(store_->IsStored(file.id),
                  IsOkAndHolds(file.name == names[0]));
    }
    EXPECT_LT(disc.stored_bytes, size);
  }
}

TEST_F(RecompressTest, ADryRunSaysTheSameAndStoresNothing) {
  for (std::string_view name : {"clone.ccd", "clone.img", "clone.sub"}) {
    ASSERT_NO_FATAL_FAILURE(Copy(name));
  }
  ASSERT_OK_AND_ASSIGN(StoredDisc dry, Recompress("clone.ccd", true));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("clone.ccd"));
  EXPECT_EQ(dry.stored_bytes, disc.stored_bytes);
  // All but the sheet was made again.
  EXPECT_EQ(dry.rebuilt_bytes, dry.files[1].size + dry.files[2].size);
  EXPECT_EQ(dry.rebuilt_bytes, disc.rebuilt_bytes);
  EXPECT_EQ(NamesOf(dry), NamesOf(disc));
  for (size_t i = 0; i < disc.files.size(); ++i) {
    EXPECT_EQ(dry.files[i].id, disc.files[i].id);
  }
}

TEST_F(RecompressTest, TheRestOfADamagedDiscIsStored) {
  // One file is missing, and one ends within a sector.
  ASSERT_NO_FATAL_FAILURE(Copy("waves.cue"));
  ASSERT_NO_FATAL_FAILURE(Copy("waves_1.iso"));
  ASSERT_NO_FATAL_FAILURE(Copy("waves_3.wav", 20 * 2352 + 1000));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("waves.cue"));
  EXPECT_THAT(NamesOf(disc),
              ElementsAre("waves.cue", "waves_1.iso", "waves_3.wav"));
  EXPECT_THAT(disc.missing, ElementsAre("waves_2.wav"));
  ExpectWhole(disc);

  ASSERT_NO_FATAL_FAILURE(Copy("clone.ccd"));
  ASSERT_NO_FATAL_FAILURE(Copy("clone.img", 100 * 2352 + 7));
  ASSERT_OK_AND_ASSIGN(disc, Recompress("clone.ccd"));
  EXPECT_THAT(disc.missing, ElementsAre("clone.sub"));
  ExpectWhole(disc);
  ASSERT_NO_FATAL_FAILURE(Copy("clone.sub", 5000));
  ASSERT_OK_AND_ASSIGN(disc, Recompress("clone.ccd"));
  EXPECT_THAT(disc.files, SizeIs(3));
  ExpectWhole(disc);
  ASSERT_NO_FATAL_FAILURE(Write("clone.sub", ""));
  ASSERT_OK_AND_ASSIGN(disc, Recompress("clone.ccd"));
  EXPECT_THAT(disc.files, SizeIs(3));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, TracksThatWereCompressedAreStoredWithTheDisc) {
  ASSERT_NO_FATAL_FAILURE(Copy("waves.cue"));
  ASSERT_NO_FATAL_FAILURE(Copy("waves_1.iso"));
  ASSERT_NO_FATAL_FAILURE(Write("waves_2.ape", Noise(5000)));
  ASSERT_NO_FATAL_FAILURE(Copy("waves_3.wav"));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("waves.cue"));
  ASSERT_THAT(NamesOf(disc), ElementsAre("waves.cue", "waves_1.iso",
                                         "waves_2.ape", "waves_3.wav"));
  EXPECT_EQ(disc.files[2].named_as, "waves_2.wav");
  EXPECT_EQ(disc.files[3].named_as, "");
  EXPECT_THAT(disc.missing, IsEmpty());
  EXPECT_THAT(store_->IsStored(disc.files[2].id), IsOkAndHolds(true));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, ATrackThatIsAWaveFileInsteadGoesIntoTheChd) {
  ASSERT_OK_AND_ASSIGN(
      std::string sheet,
      bedrock::ReadFileToString(absl::StrCat(kDiscs, "waves.cue")));
  constexpr std::string_view kTrack = "waves_2.wav";
  size_t name_at = sheet.find(kTrack);
  ASSERT_NE(name_at, std::string::npos);
  sheet.replace(name_at, kTrack.size(), "waves_2.mp3");
  ASSERT_NO_FATAL_FAILURE(Write("waves.cue", sheet));
  for (std::string_view name : {"waves_1.iso", "waves_2.wav", "waves_3.wav"}) {
    ASSERT_NO_FATAL_FAILURE(Copy(name));
  }
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("waves.cue"));
  ASSERT_THAT(disc.files, SizeIs(4));
  EXPECT_EQ(disc.files[2].named_as, "waves_2.mp3");
  EXPECT_THAT(store_->IsStored(disc.files[2].id), IsOkAndHolds(false));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, WhatDoesNotGetSmallerStaysAsItIs) {
  std::string image = Noise(50 * 2352);
  std::string subchannel = Noise(50 * 96);
  ASSERT_NO_FATAL_FAILURE(Copy("clone.ccd"));
  ASSERT_NO_FATAL_FAILURE(Write("clone.img", image));
  ASSERT_NO_FATAL_FAILURE(Write("clone.sub", subchannel));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("clone.ccd"));
  uint64_t size = 0;
  for (const StoredFile &file : disc.files) {
    size += file.size;
    EXPECT_THAT(store_->IsStored(file.id), IsOkAndHolds(true));
    EXPECT_THAT(store_->FindRecipe(file.id), IsOkAndHolds(std::nullopt));
  }
  EXPECT_EQ(disc.stored_bytes, size);
  // And nothing else.
  EXPECT_THAT(store_->List(), IsOkAndHolds(SizeIs(3)));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, AFileThatIsNamedTwiceIsListedOnce) {
  ASSERT_NO_FATAL_FAILURE(Copy("full.bin"));
  ASSERT_NO_FATAL_FAILURE(Write("a.cue", R"(
FILE "full.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
FILE "full.bin" BINARY
TRACK 02 MODE1/2352
INDEX 01 00:00:00
)"));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("a.cue"));
  EXPECT_THAT(NamesOf(disc), ElementsAre("a.cue", "full.bin"));
  ExpectWhole(disc);
  // The same of one that is not there, and of the sheet.
  ASSERT_NO_FATAL_FAILURE(Write("b.cue", R"(
FILE "full.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
FILE "none.bin" BINARY
TRACK 02 MODE1/2352
INDEX 01 00:00:00
FILE "none.bin" BINARY
TRACK 03 MODE1/2352
INDEX 01 00:00:00
FILE "b.cue" BINARY
TRACK 04 MODE1/2352
INDEX 01 00:00:00
)"));
  ASSERT_OK_AND_ASSIGN(disc, Recompress("b.cue"));
  EXPECT_THAT(NamesOf(disc), ElementsAre("b.cue", "full.bin"));
  EXPECT_THAT(disc.missing, ElementsAre("none.bin"));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, TheSameBytesCountOnce) {
  // A bit more than half of it is noise. The second file does not begin with a
  // hunk, so the CHD has it all twice, in more bytes than one plain file.
  std::string content = Noise(28 * 5 * 2352) + std::string(28 * 3 * 2352, 'a');
  content += std::string(4 * 2352, 'b');
  ASSERT_NO_FATAL_FAILURE(Write("1.bin", content));
  ASSERT_NO_FATAL_FAILURE(Write("2.bin", content));
  ASSERT_NO_FATAL_FAILURE(Write("a.cue", R"(
FILE "1.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
FILE "2.bin" BINARY
TRACK 02 MODE1/2352
INDEX 01 00:00:00
)"));
  ASSERT_OK_AND_ASSIGN(StoredDisc disc, Recompress("a.cue"));
  EXPECT_THAT(NamesOf(disc), ElementsAre("a.cue", "1.bin", "2.bin"));
  EXPECT_EQ(disc.stored_bytes, disc.files[0].size + content.size());
  EXPECT_THAT(StoredBytes(), IsOkAndHolds(disc.stored_bytes));
  ExpectWhole(disc);
}

TEST_F(RecompressTest, WhatIsNoDiscIsRefused) {
  EXPECT_THAT(Recompress("none.cue"), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_NO_FATAL_FAILURE(Write("a.cue", "no sheet"));
  EXPECT_FALSE(Recompress("a.cue").ok());
  ASSERT_NO_FATAL_FAILURE(Write("long.cue", std::string((1 << 20) + 1, '\n')));
  EXPECT_THAT(Recompress("long.cue"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Neither of its files is there.
  ASSERT_NO_FATAL_FAILURE(Copy("gaps.cue"));
  EXPECT_THAT(Recompress("gaps.cue"),
              StatusIs(absl::StatusCode::kUnimplemented));
  // It is not clear which one is meant.
  ASSERT_NO_FATAL_FAILURE(Copy("clone.ccd"));
  ASSERT_NO_FATAL_FAILURE(Copy("clone.img"));
  ASSERT_NO_FATAL_FAILURE(Write("Clone.sub", ""));
  ASSERT_NO_FATAL_FAILURE(Write("CLONE.SUB", ""));
  EXPECT_THAT(Recompress("clone.ccd"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace refold
