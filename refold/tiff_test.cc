// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/tiff.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_photo.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsNull;
using ::testing::NotNull;
using ::testing::SizeIs;

// Three directories: the second is after the first, which has the third inside.
// It has a field with 2 numbers, 7 and 8.
std::string ThreeDirectories(bool is_big_endian) {
  std::string file = FakeTiffHeader(8, is_big_endian);
  file += FakeTiffDirectory(
      std::array{FakeTiffField{.tag = kTiffSubDirectories, .value = 200}}, 100,
      is_big_endian);
  file.resize(100);
  file += FakeTiffDirectory(
      std::array{FakeTiffField{.tag = kTiffWidth, .value = 70'000}}, 0,
      is_big_endian);
  file.resize(200);
  file += FakeTiffDirectory(
      std::array{
          FakeTiffField{.tag = kTiffStripOffsets, .value = 300, .count = 2}},
      0, is_big_endian);
  file.resize(300);
  for (char number : {'\7', '\10'}) {
    file += is_big_endian ? std::string(3, '\0') + number
                          : number + std::string(3, '\0');
  }
  return file;
}

TEST(TiffTest, EveryDirectoryIsFound) {
  for (bool is_big_endian : {false, true}) {
    auto file = InMemory(ThreeDirectories(is_big_endian));
    ASSERT_OK_AND_ASSIGN(Tiff tiff, ReadTiff(*file));
    EXPECT_EQ(tiff.is_big_endian, is_big_endian);
    ASSERT_THAT(tiff.directories, SizeIs(3));
    EXPECT_THAT(tiff.directories[0].Find(kTiffWidth), IsNull());
    // The one inside is found first.
    const TiffField *offsets = tiff.directories[1].Find(kTiffStripOffsets);
    ASSERT_THAT(offsets, NotNull());
    EXPECT_THAT(TiffNumbers(*file, tiff, *offsets, 2),
                IsOkAndHolds(ElementsAre(7, 8)));
    EXPECT_THAT(TiffNumbers(*file, tiff, *offsets, 1),
                StatusIs(absl::StatusCode::kInvalidArgument));
    const TiffField *width = tiff.directories[2].Find(kTiffWidth);
    ASSERT_THAT(width, NotNull());
    EXPECT_THAT(TiffNumbers(*file, tiff, *width, 1),
                IsOkAndHolds(ElementsAre(70'000)));
  }
}

TEST(TiffTest, ACircleOfDirectoriesEnds) {
  std::string file =
      FakeTiffHeader(8) + FakeTiffDirectory({}, 14) + FakeTiffDirectory({}, 8);
  ASSERT_OK_AND_ASSIGN(Tiff tiff, ReadTiff(*InMemory(file)));
  EXPECT_THAT(tiff.directories, SizeIs(2));
}

TEST(TiffTest, WhatIsNotThereIsLeftOut) {
  std::string whole = ThreeDirectories(false);
  // Cut anywhere, it is read as far as it goes.
  size_t most = 0;
  for (size_t size = kTiffHeaderBytes; size <= whole.size(); ++size) {
    ASSERT_OK_AND_ASSIGN(Tiff tiff, ReadTiff(*InMemory(whole.substr(0, size))));
    EXPECT_GE(tiff.directories.size(), most);
    most = tiff.directories.size();
    for (const TiffDirectory &directory : tiff.directories) {
      for (const TiffField &field : directory.fields) {
        EXPECT_LE(field.offset + field.size, size);
      }
    }
  }
  EXPECT_EQ(most, 3);
}

TEST(TiffTest, OthersAreRefused) {
  for (std::string_view bytes :
       {"", "II*", "II+\0\0\0\0\0\0", "MM*\0\0\0\0\0\0", "\x89PNG\r\n\x1a\n"}) {
    EXPECT_THAT(ReadTiff(*InMemory(bytes)),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace refold
