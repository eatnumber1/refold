// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_disc.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_gamecube.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::Lt;
using Gaps = FakeGameCube::Gaps;

absl::StatusOr<std::unique_ptr<const Bytes>> Rebuild(
    std::string_view map, std::span<const std::string> data) {
  std::vector<std::unique_ptr<const Bytes>> inputs = Own(InMemory(map));
  for (const std::string &part : data) inputs.push_back(InMemory(part));
  return OpenOwning(GameCubeDiscFunction(), "", std::move(inputs));
}

// A SplitDisc with the bytes of its parts.
struct Split {
  std::string map;
  std::vector<std::string> data;
  uint64_t padding_bytes = 0;
  uint64_t filled_bytes = 0;
};

absl::StatusOr<Split> SplitOf(std::string_view image) {
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSIGN_OR_RETURN(SplitDisc disc, SplitGameCubeDisc(*file));
  Split split = {.map = disc.map,
                 .data = {},
                 .padding_bytes = disc.padding_bytes,
                 .filled_bytes = disc.filled_bytes};
  for (const std::unique_ptr<const Bytes> &part : disc.data) {
    ASSIGN_OR_RETURN(split.data.emplace_back(), ReadAll(*part));
  }
  return split;
}

// The data, one part after another.
std::string DataOf(const Split &split) { return absl::StrJoin(split.data, ""); }

// Fails unless the image comes back, whatever it is.
void ExpectComesBack(const std::string &image, Split *out = nullptr) {
  ASSERT_OK_AND_ASSIGN(Split split, SplitOf(image));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(split.map, split.data));
  ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*rebuilt));
  EXPECT_TRUE(read == image);
  if (out != nullptr) *out = std::move(split);
}

TEST(GameCubeDiscTest, StoresOnlyWhatIsUsed) {
  FakeGameCube disc = {.files = MakeGameFiles(5, 300'000)};
  std::string image = MakeGameCube(disc);
  Split split;
  ExpectComesBack(image, &split);
  std::string data = DataOf(split);
  EXPECT_EQ(data.size() + split.padding_bytes + split.filled_bytes,
            image.size());
  // Five files, the program and the headers, and no gap.
  EXPECT_LT(data.size(), 5 * 300'100 + 0x20000);
  EXPECT_LT(split.map.size(), 400U);
}

TEST(GameCubeDiscTest, ImagesOfOneDiscHaveTheSameData) {
  FakeGameCube disc = {.files = MakeGameFiles(5, 300'000)};
  Split whole;
  ExpectComesBack(MakeGameCube(disc), &whole);
  disc.gaps = Gaps::kWiped;
  Split wiped;
  ExpectComesBack(MakeGameCube(disc), &wiped);
  EXPECT_GT(wiped.filled_bytes, 1'000'000U);
  EXPECT_EQ(DataOf(whole), DataOf(wiped));
}

// The bytes of the parts of one that the other has not.
uint64_t NewBytes(const Split &split, const Split &before) {
  uint64_t bytes = 0;
  for (const std::string &part : split.data) {
    if (!absl::c_linear_search(before.data, part)) bytes += part.size();
  }
  return bytes;
}

// The images of one disc: with its padding, and with its files moved together
// by NKit's own program.
std::string ReadDisc(std::string_view name) {
  return ValueOrFailure(bedrock::ReadFileToString(
      absl::StrCat("refold/testonly/gamecube/", name)));
}

TEST(GameCubeDiscTest, FilesThatNKitMovedAddOnlyTheHeaderAndTheTable) {
  Split whole;
  ExpectComesBack(ReadDisc("padded.iso"), &whole);
  std::string image = ReadDisc("moved.iso");
  EXPECT_EQ(image.substr(0x200, 8), "NKIT v01");
  Split moved;
  ExpectComesBack(image, &moved);
  // The header has 0x2440 bytes. The loader and the program have 51,000.
  EXPECT_THAT(NewBytes(moved, whole), Lt(0x2440U + 300U));
  // The header and the table, and not the zeros after each file.
  EXPECT_THAT(NewBytes(whole, moved), 0x2440U + 137U);
}

TEST(GameCubeDiscTest, FilesInTheOppositeOrderAddOnlyTheTable) {
  FakeGameCube disc = {.files = MakeGameFiles(5, 300'000)};
  Split whole;
  ExpectComesBack(MakeGameCube(disc), &whole);
  disc.gap = 8;
  disc.is_backwards = true;
  Split moved;
  ExpectComesBack(MakeGameCube(disc), &moved);
  EXPECT_THAT(NewBytes(moved, whole), Lt(0x2440U + 300U));
}

TEST(GameCubeDiscTest, AFileOfPaddingIsNotStored) {
  FakeGameCube disc = {.files = MakeGameFiles(5, 300'000)};
  Split with;
  ExpectComesBack(MakeGameCube(disc), &with);
  disc.padding_file = 2;
  Split without;
  ExpectComesBack(MakeGameCube(disc), &without);
  EXPECT_GE(without.padding_bytes, with.padding_bytes + 300'000);
}

TEST(GameCubeDiscTest, KeepsWhatIsInAGapAndIsNoPadding) {
  std::string image = MakeGameCube({.files = MakeGameFiles(3, 100'000)});
  Split before;
  ExpectComesBack(image, &before);
  constexpr size_t kAt = 7 << 20;
  image.replace(kAt, 20, "something in the gap");
  image.replace(kAt + 5000, 3000, std::string(3000, '\xFF'));
  Split split;
  ExpectComesBack(image, &split);
  EXPECT_EQ(split.filled_bytes, before.filled_bytes + 3000);
  std::string data = DataOf(split);
  EXPECT_NE(data.find("something in the gap"), std::string::npos);
}

// A run is found whole though the generator begins anew within it.
TEST(GameCubeDiscTest, ARunMayCrossTheEndOfAStretch) {
  std::string image = MakeGameCube({.files = MakeGameFiles(3, 100'000)});
  Split before;
  ExpectComesBack(image, &before);
  // 10 bytes of it are in the second stretch, too few to be a run.
  constexpr size_t kAt = (7 << 20) + 32768 - 2990;
  image.replace(kAt, 3000, std::string(3000, '\xFF'));
  image.replace(kAt + 3000, 1, "x");
  Split split;
  ExpectComesBack(image, &split);
  EXPECT_EQ(split.filled_bytes, before.filled_bytes + 3000);
}

// Of a program with two sections, the second is no gap: it would be scanned,
// and images of the disc could stop sharing it.
TEST(GameCubeDiscTest, TheProgramIsOnePart) {
  std::string image = MakeGameCube({.files = MakeGameFiles(3, 100'000)});
  Split split;
  ExpectComesBack(image, &split);
  std::vector<uint64_t> sizes;
  for (const auto &part : split.data) sizes.push_back(part.size());
  EXPECT_THAT(sizes, Contains(0x100 + 0x9000 + 0x1000));
}

TEST(GameCubeDiscTest, FilesAreCutIntoParts) {
  std::string image = MakeGameCube(
      {.files = {std::string(70 << 20, 'a')}, .size = size_t{72} << 20});
  Split split;
  ExpectComesBack(image, &split);
  ASSERT_GE(split.data.size(), 2U);
  EXPECT_EQ(split.data[split.data.size() - 2].size(), kDataPart);
  EXPECT_EQ(split.data.back().size(), (uint64_t{70} << 20) - kDataPart);
}

// It would take minutes if each file cost as much as all before it.
TEST(GameCubeDiscTest, ManyFilesInTheOppositeOrder) {
  std::string image =
      MakeGameCube({.files = std::vector<std::string>(450'000, "abcd"),
                    .gap = 4,
                    .is_backwards = true,
                    .size = size_t{16} << 20});
  ExpectComesBack(image);
}

// The map is held in memory, so it has a limit.
TEST(GameCubeDiscTest, RefusesAnImageOfTooManyPieces) {
  std::string image = MakeGameCube(
      {.files = MakeGameFiles(3, 100'000), .size = size_t{80} << 20});
  // Runs of 32 bytes, each of another byte than the one before it.
  for (size_t at = 1 << 20; at < image.size(); ++at) {
    image[at] = static_cast<char>(at / 32 % 251);
  }
  EXPECT_THAT(SplitGameCubeDisc(*InMemory(image)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(GameCubeDiscTest, FilesThatOverlapAreStoredOnce) {
  FakeGameCube disc = {.files = MakeGameFiles(3, 100'000)};
  std::string image = MakeGameCube(disc);
  // The third file's entry is that of the second one, but for the name.
  constexpr size_t kTableAt = 0x14000;
  image.replace(kTableAt + 12 * 4 + 4, 8, image, kTableAt + 12 * 3 + 4, 8);
  Split split;
  ExpectComesBack(image, &split);
  std::string data = DataOf(split);
  EXPECT_EQ(data.size() + split.padding_bytes + split.filled_bytes,
            image.size());
}

// Files that begin at any place and are of any size, with parts of others.
TEST(GameCubeDiscTest, AnyTableComesBack) {
  std::mt19937 random(5);
  std::string image = MakeGameCube(
      {.files = MakeGameFiles(20, 10'000), .gap = 5'000, .size = 1 << 20});
  constexpr size_t kTableAt = 0x14000;
  for (int round = 0; round < 20; ++round) {
    std::string damaged = image;
    for (int i = 0; i < 30; ++i) {
      damaged[kTableAt + random() % (12 * 22)] =
          static_cast<char>(random() % 24);
    }
    // What says where the loader, the program and the table are.
    if (round % 4 == 1) {
      damaged[0x420 + random() % 12] = static_cast<char>(random() % 256);
    }
    if (round % 4 == 2) {
      damaged[0x2440 + 0x14 + random() % 8] = static_cast<char>(random() % 256);
    }
    ExpectComesBack(damaged);
  }
}

TEST(GameCubeDiscTest, AnImageThatIsCutShortComesBack) {
  std::string image = MakeGameCube({.files = MakeGameFiles(3, 100'000)});
  for (size_t size : {size_t{0x440}, size_t{0x2441}, size_t{0x8001},
                      size_t{0x14003}, size_t{250'001}}) {
    ExpectComesBack(image.substr(0, size));
  }
}

TEST(GameCubeDiscTest, RefusesWhatIsNoDisc) {
  EXPECT_THAT(SplitGameCubeDisc(*InMemory("")),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(SplitGameCubeDisc(*InMemory(std::string(100'000, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(GameCubeDiscTest, FindsDamageInTheMap) {
  ASSERT_OK_AND_ASSIGN(
      Split split, SplitOf(MakeGameCube({.files = MakeGameFiles(3, 100'000)})));
  for (size_t i = 0; i < split.map.size(); ++i) {
    std::string damaged = split.map;
    damaged[i] ^= 1;
    EXPECT_THAT(Rebuild(damaged, split.data),
                StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(Rebuild(split.map.substr(0, i), split.data),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(OpenOwning(GameCubeDiscFunction(), "x", Own(InMemory(split.map))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(GameCubeDiscFunction(), "", {}),
              StatusIs(absl::StatusCode::kDataLoss));
}

// Damage that the hash does not find, such as that of a program that wrote it.
TEST(GameCubeDiscTest, RefusesAWrongMapWithARightHash) {
  auto open = [](std::string_view seed, uint64_t count,
                 std::string_view pieces) {
    std::string map(seed);
    AppendNumber(map, count);
    map += pieces;
    AppendHash(map);
    return Rebuild(map, std::array<std::string, 1>{"0123456789"}).status();
  };
  constexpr std::string_view kSeed("\1\0\0\0\0\0\0\0", 8);
  // 3 bytes of data from 2.
  ASSERT_THAT(open(kSeed, 1, "\x0C\x04"), IsOk());
  const std::vector<std::tuple<std::string, uint64_t, std::string>> kWrong = {
      {std::string(8, '\xFF'), 1, "\x0C\x04"},  // The seed has 32 bits.
      {std::string(kSeed.substr(0, 5)), 0, ""},
      {std::string(kSeed), 2, "\x0C\x04"},
      {std::string(kSeed), 1, "\x0C"},
      {std::string(kSeed), 1, "\x0C\x04\x05"},
      {std::string(kSeed), uint64_t{1} << 40, "\x0C\x04"},
      // An empty piece of padding, a kind that is not there, a fill without
      // its byte, and a size that does not end.
      {std::string(kSeed), 1, "\x01"},
      {std::string(kSeed), 1, "\x0F"},
      {std::string(kSeed), 1, "\x0E"},
      {std::string(kSeed), 1, std::string(11, '\xFF')},
  };
  for (const auto &[seed, count, pieces] : kWrong) {
    EXPECT_THAT(open(seed, count, pieces),
                StatusIs(absl::StatusCode::kDataLoss))
        << count << " " << absl::CHexEscape(pieces);
  }
  // Data before the first byte.
  EXPECT_FALSE(open(kSeed, 1, "\x0C\x05").ok());
  // More pieces than a split makes.
  constexpr size_t kMany = (size_t{1} << 20) + 1;
  EXPECT_THAT(open(kSeed, kMany, std::string(kMany, '\x05')),
              StatusIs(absl::StatusCode::kDataLoss));
}

// Data that is too short is an error, and is never read past its end.
TEST(GameCubeDiscTest, RefusesDataThatIsTooShort) {
  ASSERT_OK_AND_ASSIGN(
      Split split, SplitOf(MakeGameCube({.files = MakeGameFiles(3, 100'000)})));
  split.data.pop_back();
  EXPECT_THAT(Rebuild(split.map, split.data),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// What is made of a map may never change: a stored one would be lost.
TEST(GameCubeDiscTest, Version1MeansTheSameForever) {
  // The seed 1, and 5 pieces, each its size times 4 and its kind: 3 bytes of
  // data from 2, 4 of padding, 3 zeros, 2 bytes of data from 0 and 1 of
  // padding. The hash is left out here. The padding is from a program apart
  // from this one.
  std::string map(
      "\1\0\0\0\0\0\0\0"
      "\5\0\0\0\0\0\0\0"
      "\x0C\x04"
      "\x11"
      "\x0E\0"
      "\x08\x09"
      "\x05",
      24);
  AppendHash(map);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> disc,
                       Rebuild(map, std::array<std::string, 1>{"0123456789"}));
  EXPECT_THAT(ReadAll(*disc), IsOkAndHolds(std::string("234\x58\xFC\x2A\xA5"
                                                       "\0\0\0"
                                                       "01"
                                                       "\x27",
                                                       13)));
  EXPECT_EQ(GameCubeDiscFunction()->version(), 1U);
  EXPECT_EQ(GameCubeDiscFunction()->name(), "gamecube-disc");
}

}  // namespace
}  // namespace refold
