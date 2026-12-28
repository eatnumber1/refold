// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lytro.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_photo.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::Eq;

constexpr FakeSensor kSensor = {.width = 16, .rows = 6, .has_lenses = true};

absl::StatusOr<std::optional<LytroPicture>> Find(std::string_view file) {
  return FindLytroPicture(*InMemory(file));
}

TEST(LytroTest, ThePictureIsFound) {
  std::string file = FakeLfr(kSensor);
  std::string samples = LensBytes(MakeSensorPicture(kSensor));
  ASSERT_OK_AND_ASSIGN(std::optional<LytroPicture> picture, Find(file));
  ASSERT_TRUE(picture.has_value());
  EXPECT_THAT(picture->width, Eq(16U));
  EXPECT_THAT(picture->rows, Eq(6U));
  EXPECT_TRUE(file.substr(picture->offset, picture->size) == samples);
}

TEST(LytroTest, OtherFilesHaveNone) {
  std::string file = FakeLfr(kSensor);
  EXPECT_THAT(Find(""), IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(Find("\x89LFP"), IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(Find(file.substr(0, 16)), IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(Find("x" + file), IsOkAndHolds(Eq(std::nullopt)));
  std::string other = file;
  other[3] = 'M';
  EXPECT_THAT(Find(other), IsOkAndHolds(Eq(std::nullopt)));
}

// `text` is JSON beside a section of 20 bytes.
absl::StatusOr<bool> IsFoundBy(std::string_view text) {
  std::string file = FakeLfr(kSensor).substr(0, 16) + FakeLytroSection(text) +
                     FakeLytroSection("12345678901234567890");
  absl::StatusOr<std::optional<LytroPicture>> picture = Find(file);
  if (!picture.ok()) return picture.status();
  return picture->has_value();
}

TEST(LytroTest, OnlyNumbersThatGiveTheSizeCount) {
  EXPECT_THAT(IsFoundBy(R"({"width":8,"height":2})"), IsOkAndHolds(true));
  EXPECT_THAT(IsFoundBy(R"({"height":4,"a":0,"width": 4})"),
              IsOkAndHolds(true));
  EXPECT_THAT(IsFoundBy(R"("width":8,"height":2})"), IsOkAndHolds(false));
  EXPECT_THAT(IsFoundBy(R"({"width":8,"height":3})"), IsOkAndHolds(false));
  EXPECT_THAT(IsFoundBy(R"({"width":2,"height":8})"), IsOkAndHolds(false));
  EXPECT_THAT(IsFoundBy(R"({"width":0,"height":2})"), IsOkAndHolds(false));
  EXPECT_THAT(IsFoundBy(R"({"width":"8","height":2})"), IsOkAndHolds(false));
  // 2^64 + 8.
  EXPECT_THAT(IsFoundBy(R"({"width":18446744073709551624,"height":2})"),
              IsOkAndHolds(false));
  EXPECT_THAT(IsFoundBy(R"({"height":2,"width")"), IsOkAndHolds(false));
}

// Whatever is damaged, a picture that is found lies in the file.
TEST(LytroTest, DamageGivesAPictureInTheFileOrNone) {
  std::string file = FakeLfr(kSensor);
  size_t found = 0;
  auto look = [&](std::string_view damaged) {
    ASSERT_OK_AND_ASSIGN(std::optional<LytroPicture> picture, Find(damaged));
    if (!picture.has_value()) return;
    ++found;
    ASSERT_LE(picture->offset, damaged.size());
    EXPECT_LE(picture->size, damaged.size() - picture->offset);
    EXPECT_THAT(picture->width / 4 * 5 * picture->rows, Eq(picture->size));
  };
  for (size_t i = 0; i < file.size(); ++i) {
    look(std::string_view(file).substr(0, i));
    for (int bit = 0; bit < 8; ++bit) {
      std::string damaged = file;
      damaged[i] ^= static_cast<char>(1U << bit);
      look(damaged);
    }
  }
  EXPECT_GT(found, 0U);
  EXPECT_LT(found, file.size() * 8);
}

}  // namespace
}  // namespace refold
