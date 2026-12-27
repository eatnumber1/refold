// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_padding.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

uint32_t SeedOf(std::string_view id, uint8_t number) {
  std::array<uint8_t, kPaddingSeedBytes> header = {};
  for (size_t i = 0; i < id.size(); ++i) {
    header[i] = static_cast<uint8_t>(id[i]);
  }
  header[6] = number;
  return PaddingSeed(header);
}

std::shared_ptr<const Bytes> PaddingOf(uint32_t seed, uint64_t offset,
                                       uint64_t size) {
  return PaddingBytes(std::make_shared<DiscPadding>(seed), offset, size);
}

std::vector<uint8_t> Read(const Bytes &bytes, uint64_t offset, size_t size) {
  std::vector<uint8_t> out(size);
  EXPECT_THAT(bytes.ReadAt(offset, out), IsOk());
  return out;
}

// From the tests of nod 2.0.0-alpha.9 (src/util/lfg.rs), whose author had the
// real discs: 16 bytes of the padding of three of them.
TEST(GameCubePaddingTest, IsThatOfRealDiscs) {
  EXPECT_THAT(Read(*PaddingOf(SeedOf("GALE", 0), 0x600000, 16), 0, 16),
              ElementsAre(0xE9, 0x47, 0x67, 0xBD, 0x41, 0x50, 0x4D, 0x5D, 0x61,
                          0x48, 0xB1, 0x99, 0xA0, 0x12, 0x0C, 0xBA));
  EXPECT_THAT(Read(*PaddingOf(SeedOf("GALE", 0), 0x608000, 16), 0, 16),
              ElementsAre(0xE2, 0xBB, 0xBD, 0x77, 0xDA, 0xB2, 0x22, 0x42, 0x1C,
                          0x0C, 0x0B, 0xFC, 0xAC, 0x06, 0xEA, 0xD0));
  EXPECT_THAT(Read(*PaddingOf(SeedOf("GPIE", 0), 0x322904, 16), 0, 16),
              ElementsAre(0x97, 0xD8, 0x23, 0x0B, 0x12, 0xAA, 0x20, 0x45, 0xC2,
                          0xBD, 0x71, 0x8C, 0x30, 0x32, 0xC5, 0x2F));
}

// Of the same tests: the last 16 bytes of one stretch and the first of the
// next.
TEST(GameCubePaddingTest, BeginsAnewAtEachStretch) {
  EXPECT_THAT(Read(*PaddingOf(SeedOf("GM8E", 0), 0x27FF0, 32), 0, 32),
              ElementsAre(0xAD, 0x6F, 0x21, 0xBE, 0x05, 0x57, 0x10, 0xED, 0xEA,
                          0xB0, 0x8E, 0xFD, 0x91, 0x58, 0xA2, 0x0E, 0xDC, 0x0D,
                          0x59, 0xC0, 0x02, 0x98, 0xA5, 0x00, 0x39, 0x5B, 0x68,
                          0xA6, 0x5D, 0x53, 0x2D, 0xB6));
}

TEST(GameCubePaddingTest, TheSecondDiscOfASetHasOther) {
  EXPECT_EQ(SeedOf("GALE", 1), SeedOf("GALE", 0) ^ 1U);
  EXPECT_NE(Read(*PaddingOf(SeedOf("GALE", 1), 0, 16), 0, 16),
            Read(*PaddingOf(SeedOf("GALE", 0), 0, 16), 0, 16));
}

TEST(GameCubePaddingTest, ReadsTheSameFromAnyPlace) {
  constexpr uint64_t kOffset = 0x7FFD;
  constexpr size_t kSize = 3 * kPaddingStretch;
  std::shared_ptr<const Bytes> padding = PaddingOf(1, kOffset, kSize);
  ASSERT_EQ(padding->size(), kSize);
  std::vector<uint8_t> whole = Read(*padding, 0, kSize);
  for (size_t at : {size_t{0}, size_t{1}, size_t{3}, size_t{4}, size_t{2083},
                    kPaddingStretch, kSize - 9}) {
    EXPECT_EQ(
        Read(*padding, at, 9),
        std::vector<uint8_t>(whole.begin() + static_cast<ptrdiff_t>(at),
                             whole.begin() + static_cast<ptrdiff_t>(at) + 9))
        << at;
  }
  std::array<uint8_t, 2> out;
  EXPECT_THAT(padding->ReadAt(kSize - 1, out),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// Many pieces share one, which keeps what it made last.
TEST(GameCubePaddingTest, PiecesThatTakeTurnsAreRight) {
  auto shared = std::make_shared<DiscPadding>(1);
  std::shared_ptr<const Bytes> first = PaddingBytes(shared, 100, 50);
  std::shared_ptr<const Bytes> other = PaddingBytes(shared, 0x12345, 50);
  std::vector<uint8_t> of_first = Read(*PaddingOf(1, 100, 50), 0, 50);
  std::vector<uint8_t> of_other = Read(*PaddingOf(1, 0x12345, 50), 0, 50);
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(Read(*first, 0, 50), of_first);
    EXPECT_EQ(Read(*other, 0, 50), of_other);
  }
}

}  // namespace
}  // namespace refold
