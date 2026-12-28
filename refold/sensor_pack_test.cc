// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr size_t kWidth = 60;

std::string Picture(size_t rows) {
  return SensorBytes(MakeSensorPicture({.width = kWidth, .rows = rows}));
}

// "" if there is none.
absl::StatusOr<std::string> RecordOf(std::string_view picture, size_t width,
                                     size_t chunk_rows,
                                     bool has_lenses = false) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(
      bool is_written,
      WriteSensorPicture({.has_lenses = has_lenses, .chunk_rows = chunk_rows},
                         *InMemory(picture), width, file));
  if (!is_written) return "";
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(std::string_view record) {
  return OpenOwning(SensorPictureFunction(), "", Own(InMemory(record)));
}

absl::StatusOr<std::string> Rebuild(std::string_view record) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> picture, Open(record));
  return ReadAll(*picture);
}

TEST(SensorPackTest, PicturesOfAnyNumberOfRowsComeBack) {
  for (size_t rows = 1; rows < 30; ++rows) {
    std::string picture = Picture(rows);
    ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(picture, kWidth, 8));
    EXPECT_THAT(Rebuild(record), IsOkAndHolds(picture)) << rows;
  }
}

TEST(SensorPackTest, AnyPartCanBeReadAlone) {
  std::string picture = Picture(40);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(picture, kWidth, 8));
  for (size_t offset = 0; offset < picture.size(); offset += 331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(record));
    size_t size = std::min<size_t>(picture.size() - offset, 1000);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(picture.substr(offset, size)));
  }
}

std::string LensPicture(size_t rows) {
  return LensBytes(
      MakeSensorPicture({.width = kWidth, .rows = rows, .has_lenses = true}));
}

TEST(SensorPackTest, APictureUnderLensesComesBackInAnyPart) {
  std::string picture = LensPicture(40);
  ASSERT_OK_AND_ASSIGN(std::string record,
                       RecordOf(picture, kWidth, 16, /*has_lenses=*/true));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> opened,
      OpenOwning(LensPictureFunction(), "", Own(InMemory(record))));
  EXPECT_THAT(ReadAll(*opened), IsOkAndHolds(picture));
  for (size_t offset = 0; offset < picture.size(); offset += 331) {
    size_t size = std::min<size_t>(picture.size() - offset, 500);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(picture.substr(offset, size)));
  }
  // The other function does not take it for its own.
  EXPECT_THAT(Rebuild(record), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(SensorPackTest, TheWidthUnderLensesIsOfWholeGroups) {
  std::string picture = LensPicture(4);
  EXPECT_THAT(RecordOf(picture + "x", kWidth, 8, /*has_lenses=*/true),
              IsOkAndHolds(""));
  for (size_t width : {kWidth - 2, kWidth + 4, size_t{0}, size_t{2}}) {
    EXPECT_THAT(RecordOf(picture, width, 8, /*has_lenses=*/true),
                IsOkAndHolds(""))
        << width;
  }
}

TEST(SensorPackTest, DamageUnderLensesIsAnErrorAndNeverOtherBytes) {
  std::string picture = LensPicture(4);
  ASSERT_OK_AND_ASSIGN(std::string record,
                       RecordOf(picture, kWidth, 8, /*has_lenses=*/true));
  size_t errors = 0;
  for (size_t i = 0; i < record.size(); ++i) {
    std::string damaged = record;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x10);
    absl::StatusOr<std::unique_ptr<const Bytes>> opened =
        OpenOwning(LensPictureFunction(), "", Own(InMemory(damaged)));
    absl::StatusOr<std::string> rebuilt =
        opened.ok() ? ReadAll(**opened) : opened.status();
    if (rebuilt.ok()) {
      EXPECT_EQ(*rebuilt, picture);
      continue;
    }
    ++errors;
    EXPECT_THAT(rebuilt, StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_GT(errors, record.size() - 8);
}

TEST(SensorPackTest, WhatIsNoPictureOfTheWidthIsRefused) {
  std::string picture = Picture(4);
  EXPECT_THAT(RecordOf("", kWidth, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(picture + "x", kWidth, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(picture, kWidth + 1, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(picture, 0, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(picture, 1, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(picture, size_t{1} << 40, 8), IsOkAndHolds(""));
  // More bits than a sample may have.
  picture[0] = 1;
  picture[1] = '\x80';
  EXPECT_THAT(RecordOf(picture, kWidth, 8), IsOkAndHolds(""));
}

TEST(SensorPackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string picture = Picture(4);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(picture, kWidth, 8));
  size_t errors = 0;
  for (size_t i = 0; i < record.size(); ++i) {
    std::string damaged = record;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x10);
    absl::StatusOr<std::string> rebuilt = Rebuild(damaged);
    if (rebuilt.ok()) {
      // The last bits of a chunk may say nothing.
      EXPECT_EQ(*rebuilt, picture);
      continue;
    }
    ++errors;
    EXPECT_THAT(rebuilt, StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_GT(errors, record.size() - 8);
}

TEST(SensorPackTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(Picture(4), kWidth, 8));
  std::unique_ptr<const Function> function = SensorPictureFunction();
  EXPECT_THAT(OpenOwning(*function, "x", Own(InMemory(record))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, "", {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      OpenOwning(*function, "", Own(InMemory(record), InMemory(record))),
      StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
