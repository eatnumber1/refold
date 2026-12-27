// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/bit_coder.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::IsEmpty;
using ::testing::Lt;
using ::testing::SizeIs;

struct Bit {
  bool bit = false;
  uint16_t chance = 0;
};

// The chances of some are the least and the most that there are.
std::vector<Bit> RandomBits(std::mt19937 &random, size_t count) {
  std::vector<Bit> bits(count);
  for (Bit &bit : bits) {
    bit.bit = random() % 2 == 0;
    bit.chance = static_cast<uint16_t>(random());
    if (random() % 4 == 0) bit.chance = 0;
    if (random() % 4 == 0) bit.chance = std::numeric_limits<uint16_t>::max();
  }
  return bits;
}

TEST(BitCoderTest, ReadsWhatItWroteWhateverTheChances) {
  std::mt19937 random(1);
  for (size_t count = 0; count < 500; ++count) {
    std::vector<Bit> bits = RandomBits(random, count);
    BitCoder writer;
    EXPECT_FALSE(writer.reads());
    for (const Bit &bit : bits) {
      ASSERT_EQ(writer.Code(bit.bit, bit.chance), bit.bit);
    }
    std::vector<uint8_t> bytes = writer.Finish();
    BitCoder reader(bytes);
    EXPECT_TRUE(reader.reads());
    for (const Bit &bit : bits) {
      // It does not look at what it is given.
      ASSERT_EQ(reader.Code(!bit.bit, bit.chance), bit.bit);
    }
  }
}

TEST(BitCoderTest, ALikelyBitTakesLittle) {
  BitCoder writer;
  for (int i = 0; i < 100'000; ++i) {
    writer.Code(true, std::numeric_limits<uint16_t>::max() - 100);
  }
  EXPECT_THAT(writer.Finish(), SizeIs(Lt(40U)));
}

TEST(BitCoderTest, NothingTakesNothing) {
  EXPECT_THAT(BitCoder().Finish(), IsEmpty());
}

}  // namespace
}  // namespace refold
