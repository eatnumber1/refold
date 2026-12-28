// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packing_ways.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/answers.h"

namespace refold {
namespace {

TEST(PackingWaysTest, EachPacksWhatCanBePacked) {
  std::mt19937 random(1);
  std::vector<uint8_t> noise(100'000);
  for (uint8_t &byte : noise) byte = static_cast<uint8_t>(random() & 0xFF);
  // Of 2 bits each.
  std::vector<uint8_t> quarter = noise;
  for (uint8_t &byte : quarter) byte &= 3;
  for (const PackingWay &way : PackingWays()) {
    SCOPED_TRACE(way.name);
    ASSERT_OK_AND_ASSIGN(uint64_t size, way.packed_size(noise));
    EXPECT_GE(size, 100'000U);
    EXPECT_LT(size, 101'000U);
    ASSERT_OK_AND_ASSIGN(size, way.packed_size(quarter));
    EXPECT_GE(size, 25'000U);
    // A difference of two such numbers has more than 2 bits.
    EXPECT_LT(size, 45'000U);
  }
}

uint64_t SizeBy(std::string_view name, std::span<const uint8_t> data) {
  for (const PackingWay &way : PackingWays()) {
    if (way.name == name) return ValueOrFailure(way.packed_size(data));
  }
  ADD_FAILURE() << "no way " << name;
  return 0;
}

// One byte of each row in turn, a little more than the one before it in its
// row.
std::vector<uint8_t> Rows(size_t rows) {
  std::mt19937 random(2);
  std::vector<uint8_t> bytes;
  std::vector<uint32_t> at(rows, 0);
  for (int i = 0; i < 40'000; ++i) {
    for (uint32_t &row : at) {
      row += random() % 4;
      bytes.push_back(static_cast<uint8_t>(row & 0xFF));
    }
  }
  return bytes;
}

TEST(PackingWaysTest, EachFilterIsTheOneThatItsNameSays) {
  std::vector<uint8_t> two = Rows(2);
  EXPECT_LT(SizeBy("xz_delta2", two) * 10, SizeBy("xz_delta4", two) * 9);
  std::vector<uint8_t> four = Rows(4);
  EXPECT_LT(SizeBy("xz_delta4", four) * 10, SizeBy("xz_delta2", four) * 9);

  // Calls of a few functions, each with a number after it.
  std::mt19937 random(3);
  std::vector<uint8_t> code;
  std::vector<uint8_t> x86;
  for (uint32_t i = 0; i < 20'000; ++i) {
    uint32_t target = (random() % 8) * 4096;
    uint32_t bl = 0x48000001 | ((target - i * 8) & 0x03FFFFFC);
    uint8_t noise = random() & 15;
    for (int shift = 24; shift >= 0; shift -= 8) {
      code.push_back(static_cast<uint8_t>(bl >> shift & 0xFF));
    }
    // An instruction that is one byte and a number.
    code.insert(code.end(), {0x38, 0x60, 0, noise});
    uint32_t call = target - (i * 8 + 5);
    x86.push_back(0xE8);
    for (int shift = 0; shift < 32; shift += 8) {
      x86.push_back(static_cast<uint8_t>(call >> shift & 0xFF));
    }
    x86.insert(x86.end(), {0x90, 0x6A, noise});
  }
  EXPECT_LT(SizeBy("xz_powerpc", code) * 10, SizeBy("xz", code) * 8);
  EXPECT_LT(SizeBy("xz_powerpc", code) * 10, SizeBy("xz_x86", code) * 8);
  EXPECT_LT(SizeBy("xz_x86", x86) * 10, SizeBy("xz", x86) * 8);
  EXPECT_LT(SizeBy("xz_x86", x86) * 10, SizeBy("xz_powerpc", x86) * 8);
}

}  // namespace
}  // namespace refold
