// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/iso_image.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/real_iso.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

using Files = std::vector<std::pair<std::string, std::string>>;

// The name and the bytes of each file. nullopt if it is no image.
absl::StatusOr<std::optional<Files>> FilesOf(std::string_view image) {
  absl::StatusOr<std::optional<std::vector<IsoFile>>> found =
      FindIsoFiles(*InMemory(image));
  if (!found.ok()) return found.status();
  if (!found->has_value()) return std::nullopt;
  Files files;
  uint64_t end = 0;
  for (const IsoFile &file : **found) {
    EXPECT_GE(file.offset, end);
    end = file.offset + file.size;
    EXPECT_LE(end, image.size());
    files.emplace_back(file.name, image.substr(file.offset, file.size));
  }
  return files;
}

std::array<IsoMember, 4> Members() {
  return {{{.name = "A.TXT", .contents = "first"},
           {.name = "DIR/B.BIN", .contents = std::string(5'000, 'b')},
           {.name = "DIR/DEEP/C", .contents = std::string(2'048, 'c')},
           {.name = "EMPTY.TXT", .contents = ""}}};
}

TEST(IsoImageTest, EachFileIsFoundInAnyFormOfImage) {
  for (const std::vector<std::string> &switches :
       std::vector<std::vector<std::string>>{
           {}, {"-R"}, {"-J"}, {"-R", "-J", "-udf"}, {"-iso-level", "4"}}) {
    EXPECT_THAT(
        FilesOf(Iso(Members(), switches)),
        IsOkAndHolds(Optional(UnorderedElementsAre(
            Pair("A.TXT", "first"), Pair("DIR/B.BIN", std::string(5'000, 'b')),
            Pair("DIR/DEEP/C", std::string(2'048, 'c'))))))
        << (switches.empty() ? "" : switches[0]);
  }
}

TEST(IsoImageTest, ADirectoryMayTakeManySectors) {
  std::vector<IsoMember> members;
  for (int i = 0; i < 300; ++i) {
    std::string number = std::to_string(1'000 + i);
    members.push_back({.name = "D/" + number, .contents = number});
  }
  ASSERT_OK_AND_ASSIGN(std::optional<Files> files, FilesOf(Iso(members)));
  ASSERT_TRUE(files.has_value());
  EXPECT_THAT(files->size(), Eq(members.size()));
  for (const auto &[name, contents] : *files) EXPECT_EQ(name, "D/" + contents);
}

// Where the record of the file begins.
size_t RecordOf(std::string_view image, std::string_view name) {
  size_t place = image.find(name);
  EXPECT_NE(place, std::string_view::npos);
  return place - 33;
}

// genisoimage would make one of a file of 4 GiB, which is too long for a test,
// so here two files of an image are made one.
TEST(IsoImageTest, AFileOfTwoExtentsIsOne) {
  const std::array members = {
      IsoMember{.name = "A.BIN", .contents = std::string(2'048, 'a')},
      IsoMember{.name = "B.BIN", .contents = std::string(100, 'b')}};
  std::string image = Iso(members);
  constexpr size_t kFlags = 25;
  size_t first = RecordOf(image, "A.BIN;1");
  size_t second = RecordOf(image, "B.BIN;1");
  image[first + kFlags] = static_cast<char>(0x80);
  image[second + 33] = 'A';
  EXPECT_THAT(FilesOf(image),
              IsOkAndHolds(Optional(ElementsAre(Pair(
                  "A.BIN", std::string(2'048, 'a') + std::string(100, 'b'))))));
  // Not if they lie apart.
  image[second + 2] = static_cast<char>(image[second + 2] + 1);
  EXPECT_THAT(FilesOf(image), IsOkAndHolds(Optional(IsEmpty())));
}

TEST(IsoImageTest, WhatIsInNoOnePieceIsLeftOut) {
  std::string image = Iso(Members());
  size_t record = RecordOf(image, "A.TXT;1");
  for (size_t place : {26U,     // It is interleaved.
                       13U}) {  // It is longer than the image.
    std::string other = image;
    other[record + place] = 0x7F;
    EXPECT_THAT(FilesOf(other),
                IsOkAndHolds(Optional(UnorderedElementsAre(
                    Pair("DIR/B.BIN", std::string(5'000, 'b')),
                    Pair("DIR/DEEP/C", std::string(2'048, 'c'))))));
  }
}

TEST(IsoImageTest, ADirectoryInItselfIsReadOnce) {
  std::string image = Iso(Members());
  size_t inner = RecordOf(image, std::string_view("\4DEEP", 5)) + 1;
  size_t outer = RecordOf(image, std::string_view("\3DIR", 4)) + 1;
  image.replace(inner + 2, 8, image, outer + 2, 8);
  EXPECT_THAT(FilesOf(image),
              IsOkAndHolds(Optional(UnorderedElementsAre(
                  Pair("A.TXT", "first"),
                  Pair("DIR/B.BIN", std::string(5'000, 'b'))))));
}

TEST(IsoImageTest, WhatIsNoImageHasNone) {
  std::string image = Iso(Members());
  EXPECT_THAT(FilesOf(""), IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(FilesOf(std::string(100'000, '\0')),
              IsOkAndHolds(Eq(std::nullopt)));
  // It ends before the first descriptor does, or has none of its files.
  EXPECT_THAT(FilesOf(std::string_view(image).substr(0, 17 * 2'048 - 1)),
              IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(FilesOf(std::string_view(image).substr(0, 17 * 2'048)),
              IsOkAndHolds(Optional(IsEmpty())));
  // A block of three bytes.
  image[16 * 2'048 + 128] = 3;
  EXPECT_THAT(FilesOf(image), IsOkAndHolds(Eq(std::nullopt)));
}

TEST(IsoImageTest, OneWithoutAPrimaryVolumeHasNone) {
  std::string image = Iso(Members());
  image[16 * 2'048] = 2;
  EXPECT_THAT(FilesOf(image), IsOkAndHolds(Eq(std::nullopt)));
  // Nor does one whose descriptors have no end.
  std::string many(16 * 2'048, '\0');
  for (int i = 0; i < 100; ++i) many += image.substr(16 * 2'048, 2'048);
  EXPECT_THAT(FilesOf(many), IsOkAndHolds(Eq(std::nullopt)));
}

TEST(IsoImageTest, DirectoriesThatAreTooLongAreNotRead) {
  constexpr size_t kLong = size_t{1} << 27;
  std::string image = Iso(Members());
  image.resize(image.size() + kLong);
  // One more than that, in the record of the root.
  image.replace(16 * 2'048 + 156 + 10, 4, std::string_view("\1\0\0\x08", 4));
  EXPECT_THAT(FilesOf(image), IsOkAndHolds(Eq(std::nullopt)));
}

// Changes the number of the block, which is there once with the lowest byte
// first.
void MoveTo(std::string &image, size_t record, uint32_t block) {
  for (size_t i = 0; i < 4; ++i) {
    image[record + 2 + i] = static_cast<char>(block >> (8 * i) & 0xFF);
  }
}
uint32_t BlockOf(std::string_view image, size_t record) {
  uint32_t block = 0;
  for (size_t i = 4; i > 0; --i) {
    block = block << 8 | static_cast<uint8_t>(image[record + 1 + i]);
  }
  return block;
}
constexpr size_t kRoot = 16 * 2'048 + 156;

std::string ImageOfOne() {
  return Iso(std::array{IsoMember{.name = "A.BIN", .contents = "one"}});
}

TEST(IsoImageTest, ABlockMayBeSmallerThanASector) {
  for (uint32_t size : {512U, 1'024U}) {
    std::string image = ImageOfOne();
    image[16 * 2'048 + 128] = 0;
    image[16 * 2'048 + 129] = static_cast<char>(size >> 8);
    for (size_t record : {kRoot, RecordOf(image, "A.BIN;1")}) {
      MoveTo(image, record, BlockOf(image, record) * (2'048 / size));
    }
    EXPECT_THAT(FilesOf(image),
                IsOkAndHolds(Optional(ElementsAre(Pair("A.BIN", "one")))));
  }
}

// genisoimage writes no attributes.
TEST(IsoImageTest, AFileBeginsAfterItsAttributes) {
  std::string image = ImageOfOne();
  size_t record = RecordOf(image, "A.BIN;1");
  image[record + 1] = 2;
  MoveTo(image, record, BlockOf(image, record) - 2);
  EXPECT_THAT(FilesOf(image),
              IsOkAndHolds(Optional(ElementsAre(Pair("A.BIN", "one")))));
}

TEST(IsoImageTest, OfTwoFilesInOnePlaceTheLongestIsFound) {
  const std::string content = std::string(2'048, 'a') + std::string(100, 'b');
  std::string image = Iso(
      std::array{IsoMember{.name = "A.BIN", .contents = content.substr(0, 9)},
                 IsoMember{.name = "B.BIN", .contents = content},
                 IsoMember{.name = "C.BIN", .contents = std::string(50, 'c')}});
  uint32_t block = BlockOf(image, RecordOf(image, "B.BIN;1"));
  MoveTo(image, RecordOf(image, "A.BIN;1"), block);
  // It begins in the middle of the other.
  MoveTo(image, RecordOf(image, "C.BIN;1"), block + 1);
  EXPECT_THAT(FilesOf(image),
              IsOkAndHolds(Optional(ElementsAre(Pair("B.BIN", content)))));
}

TEST(IsoImageTest, ThePrimaryVolumeNeedNotBeTheFirst) {
  std::string image = Iso(Members());
  image.replace(17 * 2'048, 2'048, image, 16 * 2'048, 2'048);
  image[16 * 2'048] = 2;
  ASSERT_OK_AND_ASSIGN(std::optional<Files> files, FilesOf(image));
  ASSERT_TRUE(files.has_value());
  EXPECT_THAT(files->size(), Eq(3U));
}

// As a disc of a few hundred kilobytes may have on purpose: directories in each
// other, and then many files, each with the names of all of them.
TEST(IsoImageTest, NamesThatAreTooLongTogetherAreNotKept) {
  constexpr size_t kDepth = 700;
  constexpr size_t kFiles = 2'000;
  constexpr size_t kSector = 2'048;
  std::string image = ImageOfOne();
  size_t first = image.size() / kSector;
  auto record = [](size_t block, size_t size, bool is_directory,
                   const std::string &name) {
    std::string bytes(33, '\0');
    bytes[0] = static_cast<char>(33 + name.size());
    for (size_t i = 0; i < 4; ++i) {
      bytes[2 + i] = static_cast<char>(block >> (8 * i) & 0xFF);
      bytes[10 + i] = static_cast<char>(size >> (8 * i) & 0xFF);
    }
    bytes[25] = is_directory ? 2 : 0;
    bytes[32] = static_cast<char>(name.size());
    return bytes + name;
  };
  std::string files;
  for (size_t i = 0; i < kFiles; ++i) {
    files += record(0, 1, false, "f");
    if (kSector - files.size() % kSector < 34) {
      files.resize((files.size() / kSector + 1) * kSector);
    }
  }
  for (size_t i = 1; i <= kDepth; ++i) {
    std::string next = record(first + i, i == kDepth ? files.size() : kSector,
                              true, std::string(200, 'd'));
    next.resize(kSector);
    image += next;
  }
  image += files;
  MoveTo(image, kRoot, static_cast<uint32_t>(first));
  EXPECT_THAT(FilesOf(image), IsOkAndHolds(Eq(std::nullopt)));
}

// FilesOf looks at where each file lies.
TEST(IsoImageTest, AnyDamageIsReadToo) {
  const std::string image = Iso(Members());
  std::mt19937 random(1);
  for (int i = 0; i < 3'000; ++i) {
    std::string damaged = image;
    for (int j = 0; j <= i % 8; ++j) {
      size_t place = 16 * 2'048 + random() % (image.size() - 16 * 2'048);
      damaged[place] = static_cast<char>(random());
    }
    if (i % 5 == 0) damaged.resize(random() % damaged.size());
    EXPECT_THAT(FilesOf(damaged), absl_testing::IsOk());
  }
}

}  // namespace
}  // namespace refold
