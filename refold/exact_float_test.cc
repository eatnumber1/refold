// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/exact_float.h"

#include <algorithm>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <random>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::Eq;

bool IsNumber(uint32_t bits) { return (bits & 0x7fff'ffffU) <= 0x7f80'0000U; }

// The bits of what is no number may differ.
void ExpectSame(ExactFloat hard, SoftFloat soft, uint32_t one, uint32_t other) {
  if (!IsNumber(hard.bits()) && !IsNumber(soft.bits())) return;
  ASSERT_THAT(hard.bits(), Eq(soft.bits())) << one << " " << other;
}

// Any bits, or a number near an edge: 0, the smallest, 1, the largest, none.
uint32_t AnyBits(std::mt19937 &random) {
  static constexpr uint32_t kEdges[] = {0,           0x0080'0000, 0x3f80'0000,
                                        0x4b00'0000, 0x7f7f'ffff, 0x7f80'0000};
  auto bits = static_cast<uint32_t>(random());
  if (random() % 3 != 0) return bits;
  uint32_t near = kEdges[random() % std::size(kEdges)] + bits % 9 - 4;
  return near ^ (bits & 0x8000'0000U);
}

TEST(ExactFloatTest, TheProcessorDoesWhatTheStandardSays) {
  ASSERT_TRUE(HasExactFloats());
  std::mt19937 random(1);
  for (int i = 0; i < 3'000'000; ++i) {
    uint32_t one = AnyBits(random);
    uint32_t other = AnyBits(random);
    // Some that nearly cancel.
    if (i % 8 == 0) other = (one ^ 0x8000'0000U) + other % 64;
    auto a = ExactFloat::FromBits(one);
    auto b = ExactFloat::FromBits(other);
    auto c = SoftFloat::FromBits(one);
    auto d = SoftFloat::FromBits(other);
    ExpectSame(a + b, c + d, one, other);
    ExpectSame(a - b, c - d, one, other);
    ExpectSame(a * b, c * d, one, other);
    ExpectSame(a / b, c / d, one, other);
    ExpectSame(SquareRoot(a), SquareRoot(c), one, other);
    ASSERT_THAT(a < b, Eq(c < d)) << one << " " << other;
    if (HasFatalFailure()) return;
  }
}

bool IsNumber(uint64_t bits) {
  return (bits & 0x7fff'ffff'ffff'ffffU) <= 0x7ff0'0000'0000'0000U;
}

void ExpectSame(ExactDouble hard, SoftDouble soft, uint64_t one,
                uint64_t other) {
  if (!IsNumber(hard.bits()) && !IsNumber(soft.bits())) return;
  ASSERT_THAT(hard.bits(), Eq(soft.bits())) << one << " " << other;
}

uint64_t AnyLongBits(std::mt19937_64 &random) {
  static constexpr uint64_t kEdges[] = {
      0, 0x0010'0000'0000'0000, 0x3ff0'0000'0000'0000, 0x7fef'ffff'ffff'ffff,
      0x7ff0'0000'0000'0000,
      // The smallest and the largest of 32 bits.
      0x3810'0000'0000'0000, 0x47ef'ffff'e000'0000};
  uint64_t bits = random();
  switch (random() % 4) {
    case 0:
      return (kEdges[random() % std::size(kEdges)] + bits % 9 - 4) ^
             (bits & 1U << 31) << 32;
    // Of a size that has a like in 32 bits.
    case 1:
      return (bits & 0x800f'ffff'ffff'ffffU) | (0x3ff - 160 + random() % 320)
                                                   << 52;
    default:
      return bits;
  }
}

TEST(ExactFloatTest, TheProcessorDoesWhatTheStandardSaysOfDoubles) {
  std::mt19937_64 random(3);
  for (int i = 0; i < 3'000'000; ++i) {
    uint64_t one = AnyLongBits(random);
    uint64_t other = AnyLongBits(random);
    // Some that nearly cancel.
    if (i % 8 == 0) other = (one ^ uint64_t{1} << 63) + other % 64;
    auto a = ExactDouble::FromBits(one);
    auto b = ExactDouble::FromBits(other);
    auto c = SoftDouble::FromBits(one);
    auto d = SoftDouble::FromBits(other);
    ExpectSame(a + b, c + d, one, other);
    ExpectSame(a - b, c - d, one, other);
    ExpectSame(a * b, c * d, one, other);
    ExpectSame(a / b, c / d, one, other);
    ExpectSame(SquareRoot(a), SquareRoot(c), one, other);
    ASSERT_THAT(a < b, Eq(c < d)) << one << " " << other;
    ExpectSame(a.Narrow(), c.Narrow(), 0, 0);
    auto half = static_cast<uint32_t>(one);
    ExpectSame(ExactDouble(ExactFloat::FromBits(half)),
               SoftDouble(SoftFloat::FromBits(half)), half, 0);
    if (HasFatalFailure()) return;
  }
}

TEST(ExactFloatTest, FunctionsAreTheSameOfAnything) {
  std::mt19937 random(2);
  for (int i = 0; i < 1'000'000; ++i) {
    uint32_t bits = AnyBits(random);
    auto a = ExactFloat::FromBits(bits);
    auto b = SoftFloat::FromBits(bits);
    ExpectSame(Exponential(a), Exponential(b), bits, 0);
    ExpectSame(Sigmoid(a), Sigmoid(b), bits, 0);
    ExpectSame(Logarithm(a), Logarithm(b), bits, 0);
    if (HasFatalFailure()) return;
  }
}

double ValueOf(ExactFloat value) {
  return static_cast<double>(std::bit_cast<float>(value.bits()));
}

// How far `made` is from `right`, in units of the last place of a float.
double Miss(ExactFloat made, double right) {
  int power = 0;
  std::frexp(right, &power);
  return std::abs(ValueOf(made) - right) / std::ldexp(1.0, power - 24);
}

TEST(ExactFloatTest, FunctionsAreClose) {
  double exponential = 0;
  double logarithm = 0;
  double near_one = 0;
  // Every 97th float.
  for (uint32_t bits = 0x0080'0000; bits < 0x7f80'0000; bits += 97) {
    auto value = ExactFloat::FromBits(bits);
    double exact = ValueOf(value);
    double right = std::log(exact);
    if (exact > 0.7 && exact < 1.42) {
      near_one =
          std::max(near_one, std::abs(ValueOf(Logarithm(value)) - right));
    } else {
      logarithm = std::max(logarithm, Miss(Logarithm(value), right));
    }
    if (exact <= 88) {
      exponential =
          std::max(exponential, Miss(Exponential(value), std::exp(exact)));
    }
    if (exact <= 87) {
      ExactFloat negative = ExactFloat(0.0F) - value;
      exponential =
          std::max(exponential, Miss(Exponential(negative), std::exp(-exact)));
    }
  }
  EXPECT_LT(exponential, 2);
  EXPECT_LT(logarithm, 2);
  EXPECT_LT(near_one, 0x1p-23);
}

TEST(ExactFloatTest, FunctionsHaveEnds) {
  auto at = [](float value) { return ValueOf(Exponential(ExactFloat(value))); };
  float infinite = std::numeric_limits<float>::infinity();
  EXPECT_THAT(at(infinite), Eq(at(88)));
  EXPECT_THAT(at(-infinite), Eq(at(-87)));
  EXPECT_THAT(at(std::numeric_limits<float>::quiet_NaN()), Eq(at(-87)));
  EXPECT_THAT(at(0), Eq(1));
  EXPECT_THAT(Logarithm(ExactFloat(1.0F)).bits(), Eq(0U));
  uint32_t least = Logarithm(ExactFloat(0x1p-126F)).bits();
  for (float value : {0.0F, -1.0F, -infinite, 0x1p-149F}) {
    EXPECT_THAT(Logarithm(ExactFloat(value)).bits(), Eq(least)) << value;
  }
  EXPECT_THAT(
      Logarithm(ExactFloat(infinite)).bits(),
      Eq(Logarithm(ExactFloat(std::numeric_limits<float>::max())).bits()));
  EXPECT_THAT(Sigmoid(ExactFloat(0.0F)).bits(), Eq(ExactFloat(0.5F).bits()));
}

// x86-64 makes the first of these of 0 / 0, and arm64 the second.
TEST(ExactFloatTest, TheBitsOfWhatIsNoNumberDoNotMatter) {
  uint32_t least = Logarithm(ExactFloat(0x1p-126F)).bits();
  for (uint32_t bits : {0xffc0'0000U, 0x7fc0'0000U, 0x7f80'0001U}) {
    auto none = ExactFloat::FromBits(bits);
    EXPECT_THAT(Logarithm(none).bits(), Eq(least));
    EXPECT_THAT(Exponential(none).bits(),
                Eq(Exponential(ExactFloat(-87.0F)).bits()));
    EXPECT_THAT(Sigmoid(none).bits(), Eq(Sigmoid(ExactFloat(87.0F)).bits()));
  }
}

TEST(ExactFloatTest, WholeNumbersGoBothWays) {
  for (int32_t value = -(1 << 22) + 1; value < 1 << 22; value += 1'001) {
    ASSERT_THAT(ValueOf(FromWhole<ExactFloat>(value)),
                Eq(static_cast<double>(value)));
    ASSERT_THAT(Nearest(FromWhole<ExactFloat>(value)), Eq(value));
  }
  EXPECT_THAT(Nearest(ExactFloat(2.5F)), Eq(2));
  EXPECT_THAT(Nearest(ExactFloat(-3.5F)), Eq(-4));
}

// Stored data depends on these.
TEST(ExactFloatTest, MakesTheSameBitsForGood) {
  uint64_t hash = 0;
  for (uint32_t bits = 0x0080'0000; bits < 0x7f80'0000; bits += 1'009) {
    auto value = ExactFloat::FromBits(bits);
    for (ExactFloat made :
         {Exponential(value), Exponential(ExactFloat(0.0F) - value),
          Logarithm(value), Sigmoid(value), SquareRoot(value)}) {
      hash = (hash ^ made.bits()) * 0x0000'0100'0000'01b3U;
    }
  }
  EXPECT_THAT(hash, Eq(9'539'366'450'839'217'259U));
}

TEST(ExactFloatTest, NoticesAnotherRounding) {
  for (int way : {FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO}) {
    ASSERT_THAT(std::fesetround(way), Eq(0));
    bool has = HasExactFloats();
    std::fesetround(FE_TONEAREST);
    EXPECT_FALSE(has) << way;
  }
  EXPECT_TRUE(HasExactFloats());
}

#ifdef __SSE__
TEST(ExactFloatTest, NoticesThatSmallNumbersAreTakenForZero) {
  uint32_t before = __builtin_ia32_stmxcsr();
  // What is made, and what is given.
  for (uint32_t bit : {0x8000U, 0x40U}) {
    __builtin_ia32_ldmxcsr(before | bit);
    bool has = HasExactFloats();
    __builtin_ia32_ldmxcsr(before);
    EXPECT_FALSE(has) << bit;
  }
}
#endif

}  // namespace
}  // namespace refold
