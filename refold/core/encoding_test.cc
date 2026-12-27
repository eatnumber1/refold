// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/encoding.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(ShortNumberTest, ComesBackAndIsShort) {
  for (uint64_t number : {uint64_t{0}, uint64_t{127}, uint64_t{128},
                          uint64_t{1} << 32, UINT64_MAX}) {
    std::string text;
    AppendShortNumber(text, number);
    Decoder decoder = {.left = text};
    EXPECT_EQ(decoder.ShortNumber(), number);
    EXPECT_TRUE(decoder.ok);
    EXPECT_THAT(decoder.left, IsEmpty());
  }
  std::string text;
  AppendShortNumber(text, 127);
  EXPECT_THAT(text, SizeIs(1));
  AppendShortNumber(text, 128);
  EXPECT_EQ(text.substr(1), "\x80\x01");
}

TEST(ShortNumberTest, WhatIsCutOrTooLongIsRefused) {
  for (std::string_view text :
       {std::string_view(""), std::string_view("\x80"),
        // 70 bits.
        std::string_view("\xff\xff\xff\xff\xff\xff\xff\xff\xff\x7f")}) {
    Decoder decoder = {.left = text};
    decoder.ShortNumber();
    EXPECT_FALSE(decoder.ok);
  }
}

TEST(DistanceTest, ComesBackInBothDirections) {
  constexpr uint64_t kFrom = uint64_t{1} << 40;
  for (uint64_t place : {kFrom, kFrom + 5, kFrom - 5, uint64_t{0}, 2 * kFrom}) {
    std::string text;
    AppendDistance(text, kFrom, place);
    Decoder decoder = {.left = text};
    EXPECT_EQ(decoder.Place(kFrom), place);
    EXPECT_TRUE(decoder.ok);
  }
  std::string near;
  AppendDistance(near, kFrom, kFrom - 5);
  EXPECT_THAT(near, SizeIs(1));
}

}  // namespace
}  // namespace refold
