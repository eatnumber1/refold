// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_plan.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/scratch.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;

std::string Little(uint64_t number, size_t size) {
  std::string bytes;
  for (size_t i = 0; i < size; ++i) {
    bytes += static_cast<char>(number >> (8 * i) & 0xFF);
  }
  return bytes;
}

// An archive may have many of these, and each has a block of up to 4 MiB in
// memory while it is open. A proof would have to be of what C++ frees when, and
// there is no such model here.
TEST(PlanGameCubeTest, AGczOfNoDiscIsNotKept) {
  constexpr uint64_t kBlock = 16'384;
  // One block, which does not unpack.
  const std::string kPacked(100, 'x');
  std::unique_ptr<const Bytes> file = InMemory(
      Little(0xB10BC001, 4) + Little(0, 4) + Little(kPacked.size(), 8) +
      Little(kBlock, 8) + Little(kBlock, 4) + Little(1, 4) + Little(0, 8) +
      Little(0, 4) + kPacked);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                       Scratch::Make(testing::TempDir(), 1 << 20));
  GameCubeFacts facts;
  EXPECT_THAT(PlanGameCube(*file, *scratch, facts),
              IsOkAndHolds(testing::Eq(std::nullopt)));
  EXPECT_EQ(facts.unplanned, 1U);
  EXPECT_TRUE(scratch->objects().empty());
}

}  // namespace
}  // namespace refold
