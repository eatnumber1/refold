// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_runs.h"

#include <array>
#include <cstdint>
#include <optional>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;

// There are few enough to try them all.
TEST(CdRunsTest, EveryAddressComesBackFromItsFrame) {
  uint64_t frames = 0;
  for (uint32_t number = 0; number < uint32_t{1} << 24; ++number) {
    std::array address = {static_cast<uint8_t>(number >> 16),
                          static_cast<uint8_t>(number >> 8),
                          static_cast<uint8_t>(number)};
    std::optional<uint64_t> frame = FrameOf(address);
    if (!frame.has_value()) continue;
    // Addresses in their order have frames in theirs, and none is left out.
    ASSERT_EQ(*frame, frames) << number;
    ASSERT_EQ(AddressOfFrame(*frame), address) << number;
    ++frames;
  }
  EXPECT_EQ(frames, kCdFrames);
}

TEST(CdRunsTest, AnAddressIsInDecimalDigits) {
  EXPECT_THAT(AddressOfFrame(150), ElementsAre(0x00, 0x02, 0x00));
  EXPECT_THAT(AddressOfFrame((12 * 60 + 34) * 75 + 56),
              ElementsAre(0x12, 0x34, 0x56));
}

}  // namespace
}  // namespace refold
