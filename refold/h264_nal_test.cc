// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_nal.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Optional;

using Bytes = std::vector<uint8_t>;

TEST(H264NalTest, PutsAThreeAfterTwoZeros) {
  EXPECT_THAT(EscapeNal(Bytes{0, 0, 1}), ElementsAre(0, 0, 3, 1));
  EXPECT_THAT(EscapeNal(Bytes{0, 0, 3}), ElementsAre(0, 0, 3, 3));
  EXPECT_THAT(EscapeNal(Bytes{0, 0, 4}), ElementsAre(0, 0, 4));
  EXPECT_THAT(EscapeNal(Bytes{0, 0, 0, 0, 0}),
              ElementsAre(0, 0, 3, 0, 0, 3, 0));
}

// So do the zeros at the end of a slice that CABAC fills up (7.4.2.10).
TEST(H264NalTest, PutsAThreeAfterTwoZerosAtTheEnd) {
  EXPECT_THAT(EscapeNal(Bytes{1, 0, 0}), ElementsAre(1, 0, 0, 3));
  EXPECT_THAT(EscapeNal(Bytes{1, 0}), ElementsAre(1, 0));
}

TEST(H264NalTest, RefusesWhatItWouldNotMake) {
  EXPECT_THAT(UnescapeNal(Bytes{0, 0, 2}), Eq(std::nullopt));
  EXPECT_THAT(UnescapeNal(Bytes{0, 0, 3, 4}), Eq(std::nullopt));
  EXPECT_THAT(UnescapeNal(Bytes{1, 0, 0}), Eq(std::nullopt));
}

// Every unit of up to 7 bytes, each of a value that is treated in its own way.
TEST(H264NalTest, GivesBackEachUnitAndEachPayload) {
  constexpr uint8_t kValues[] = {0, 1, 3, 4};
  size_t taken = 0;
  for (size_t size = 0; size <= 7; ++size) {
    for (size_t number = 0; number < size_t{1} << (2 * size); ++number) {
      Bytes bytes;
      for (size_t i = 0; i < size; ++i) {
        bytes.push_back(kValues[number >> (2 * i) & 3]);
      }
      ASSERT_THAT(UnescapeNal(EscapeNal(bytes)), Optional(Eq(bytes)));
      std::optional<Bytes> payload = UnescapeNal(bytes);
      if (!payload.has_value()) continue;
      ++taken;
      ASSERT_THAT(EscapeNal(*payload), Eq(bytes));
    }
  }
  EXPECT_GT(taken, 10000U);
}

}  // namespace
}  // namespace refold
