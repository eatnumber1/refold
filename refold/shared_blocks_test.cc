// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_blocks.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;

using Block = std::vector<uint8_t>;

bool Has(SharedBlocks &blocks, uint64_t owner, uint64_t index) {
  return blocks.Read(owner, index, 0, {});
}

TEST(SharedBlocksTest, KeepsThoseUsedLastOfAllOwnersTogether) {
  SharedBlocks blocks(10);
  uint64_t a = blocks.NewOwner();
  uint64_t b = blocks.NewOwner();
  blocks.Keep(a, 0, Block(4));
  blocks.Keep(b, 0, Block(4));
  EXPECT_FALSE(Has(blocks, a, 1));
  EXPECT_TRUE(Has(blocks, a, 0));
  // Now b's was used first.
  blocks.Keep(b, 1, Block(4));
  EXPECT_FALSE(Has(blocks, b, 0));
  EXPECT_TRUE(Has(blocks, a, 0));
  EXPECT_TRUE(Has(blocks, b, 1));
  // The same again takes the place of the first.
  blocks.Keep(b, 1, Block(4));
  EXPECT_TRUE(Has(blocks, a, 0));
  // What an owner had makes room.
  blocks.Drop(a);
  EXPECT_FALSE(Has(blocks, a, 0));
  blocks.Keep(b, 2, Block(6));
  EXPECT_TRUE(Has(blocks, b, 1));
  // One that is too long is alone.
  blocks.Keep(b, 3, Block(11));
  EXPECT_TRUE(Has(blocks, b, 3));
  EXPECT_FALSE(Has(blocks, b, 1));
}

TEST(SharedBlocksTest, GivesTheBytesThatAreAskedFor) {
  SharedBlocks blocks(10);
  uint64_t owner = blocks.NewOwner();
  blocks.Keep(owner, 7, {1, 2, 3, 4});
  std::array<uint8_t, 2> out = {};
  EXPECT_TRUE(blocks.Read(owner, 7, 1, out));
  EXPECT_THAT(out, ElementsAre(2, 3));
  EXPECT_FALSE(blocks.Read(owner, 8, 1, out));
  EXPECT_EQ(blocks.SizeOf(owner, 7), 4);
  EXPECT_EQ(blocks.SizeOf(owner, 8), std::nullopt);
}

}  // namespace
}  // namespace refold
