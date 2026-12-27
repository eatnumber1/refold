// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_filters.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "refold/testonly/rar3_encoder.h"

namespace refold {
namespace {

// Bytes with much in them that the filters look for.
std::vector<uint8_t> RandomBytes(std::mt19937 &random, size_t size) {
  std::vector<uint8_t> bytes(size);
  for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
  for (size_t i = 0; i + 5 < size; i += 1 + random() % 24) {
    bytes[i] = static_cast<uint8_t>(0xE8 + random() % 2);
    // A place that is near, whose highest byte is 0 or 255.
    bytes[i + 4] = static_cast<uint8_t>(0U - random() % 2);
  }
  return bytes;
}

class Rar3FiltersTest : public testing::TestWithParam<Rar3Filter> {};

// The encoder of the tests has the filters in a form of its own, for the
// offsets that its files have.
TEST_P(Rar3FiltersTest, DoesAndUndoes) {
  std::mt19937 random(1);
  auto kind = static_cast<Rar3FilterKind>(GetParam());
  for (int i = 0; i < 500; ++i) {
    std::vector<uint8_t> data = RandomBytes(random, random() % 700);
    uint32_t offset = static_cast<uint32_t>((random() >> 1) >> (random() % 31));
    uint32_t number = 1 + static_cast<uint32_t>(random() % 40);
    if (kind == Rar3FilterKind::kRgb) number = 6 + 3 * number;
    if (kind == Rar3FilterKind::kItanium) offset &= ~15U;
    Rar3FilterUse filter = {.kind = kind, .registers = {number}};
    std::vector<uint8_t> packed = data;
    ApplyRarFilter(filter, offset, packed);
    if (offset < 1U << 23) {
      std::string expected = ApplyRar3Filter(
          GetParam(), std::string(data.begin(), data.end()), offset, number);
      EXPECT_EQ(std::string(packed.begin(), packed.end()), expected);
    }
    UndoRarFilter(filter, offset, packed);
    EXPECT_EQ(packed, data) << "size " << data.size() << ", offset " << offset
                            << ", number " << number;
  }
}

INSTANTIATE_TEST_SUITE_P(All, Rar3FiltersTest, testing::ValuesIn(kRar3Filters));

// The byte above another is then of another colour.
TEST(Rar3FiltersTest, ALineNeedNotHaveWholePixels) {
  std::mt19937 random(3);
  for (uint32_t stride : {3U, 4U, 5U, 31U, 32U}) {
    std::vector<uint8_t> data = RandomBytes(random, 1000);
    Rar3FilterUse filter = {.kind = Rar3FilterKind::kRgb,
                            .registers = {stride}};
    std::vector<uint8_t> packed = data;
    ApplyRarFilter(filter, 0, packed);
    UndoRarFilter(filter, 0, packed);
    EXPECT_EQ(packed, data) << stride;
  }
}

TEST(Rar3FiltersTest, RedNeedNotBeFirst) {
  std::mt19937 random(2);
  for (uint32_t red : {0U, 1U, 2U, 5U, 10'000U}) {
    std::vector<uint8_t> data = RandomBytes(random, 1000);
    Rar3FilterUse filter = {.kind = Rar3FilterKind::kRgb,
                            .registers = {30, red}};
    std::vector<uint8_t> packed = data;
    ApplyRarFilter(filter, 0, packed);
    UndoRarFilter(filter, 0, packed);
    EXPECT_EQ(packed, data) << red;
  }
}

}  // namespace
}  // namespace refold
