// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_blocks.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::IsNull;
using ::testing::NotNull;

SharedBlocks::Block BlockOf(size_t size) {
  return std::make_shared<const std::vector<uint8_t>>(size);
}

TEST(SharedBlocksTest, KeepsThoseUsedLastOfAllOwnersTogether) {
  SharedBlocks blocks(10);
  uint64_t a = blocks.NewOwner();
  uint64_t b = blocks.NewOwner();
  blocks.Keep(a, 0, BlockOf(4));
  blocks.Keep(b, 0, BlockOf(4));
  EXPECT_THAT(blocks.Find(a, 1), IsNull());
  EXPECT_THAT(blocks.Find(a, 0), NotNull());
  // Now b's was used first.
  blocks.Keep(b, 1, BlockOf(4));
  EXPECT_THAT(blocks.Find(b, 0), IsNull());
  EXPECT_THAT(blocks.Find(a, 0), NotNull());
  EXPECT_THAT(blocks.Find(b, 1), NotNull());
  // The same again takes the place of the first.
  blocks.Keep(b, 1, BlockOf(4));
  EXPECT_THAT(blocks.Find(a, 0), NotNull());
  // What an owner had makes room.
  blocks.Drop(a);
  EXPECT_THAT(blocks.Find(a, 0), IsNull());
  blocks.Keep(b, 2, BlockOf(6));
  EXPECT_THAT(blocks.Find(b, 1), NotNull());
  // One that is too long is alone.
  blocks.Keep(b, 3, BlockOf(11));
  EXPECT_THAT(blocks.Find(b, 3), NotNull());
  EXPECT_THAT(blocks.Find(b, 1), IsNull());
}

}  // namespace
}  // namespace refold
