// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_step.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::AllOf;
using ::testing::DoubleNear;
using ::testing::Each;
using ::testing::Ge;
using ::testing::Le;

TEST(GeneralStepTest, ChancesAreThoseOfTheirLogits) {
  for (int32_t logit = -kMostLogit; logit <= kMostLogit; ++logit) {
    double chance = 65'536 / (1 + std::exp(-logit / 256.0));
    ASSERT_THAT(static_cast<double>(ChanceOfLogit(logit)),
                DoubleNear(chance, 1.0))
        << logit;
  }
  EXPECT_EQ(ChanceOfLogit(0), 1U << 15);
  EXPECT_EQ(ChanceOfLogit(std::numeric_limits<int32_t>::min()),
            ChanceOfLogit(-kMostLogit));
  EXPECT_EQ(ChanceOfLogit(std::numeric_limits<int32_t>::max()),
            ChanceOfLogit(kMostLogit));
}

TEST(GeneralStepTest, LogitsAreThoseOfTheirChances) {
  EXPECT_THAT(kGeneralTables.logits,
              Each(AllOf(Ge(-kMostLogit), Le(kMostLogit))));
  for (uint32_t chance = 0; chance < 65'536; chance += 4) {
    double middle = (chance + 2) / 65'536.0;
    double logit = 256 * std::log(middle / (1 - middle));
    // At the ends a step of the chance is many logits.
    double near = 1 + 256 / std::min(chance + 2, 65'534 - chance);
    ASSERT_THAT(
        static_cast<double>(LogitOfChance(static_cast<uint16_t>(chance))),
        DoubleNear(logit, near))
        << chance;
  }
}

// The proof takes these for granted, and that what it shows of the ends holds
// between them.
TEST(GeneralStepTest, NumbersStayInTheirRanges) {
  EXPECT_THAT(kGeneralTables.rates, Each(AllOf(Ge(1), Le(2'560))));
  for (int32_t logit = -kMostLogit; logit <= kMostLogit; ++logit) {
    for (int32_t weight : {-kMostWeight - 1, kMostWeight}) {
      ASSERT_LE(std::abs(WeighedLogit(logit, weight)), kMostWeighedLogit);
    }
  }
  for (size_t kind = 0; kind < kSeenKinds; ++kind) {
    SeenBits seen = {.chance = FirstChanceOfKind(kind)};
    ASSERT_EQ(KindOfSeen({.chance = seen.chance, .count = 1, .last = 1},
                         LogitOfChance(seen.chance)) >>
                  6,
              kind >> 6);
  }
}

TEST(GeneralStepTest, WhatIsSeenAllTheTimeGetsLikely) {
  SeenBits seen;
  LearnedChance learned;
  for (int i = 0; i < 2'000; ++i) {
    seen.Learn(true, kGeneralTables.rates[seen.count]);
    learned.Learn(true, kGeneralTables.rates[learned.count()], 1023);
  }
  EXPECT_GT(seen.chance, 65'000);
  EXPECT_EQ(seen.count, 255);
  EXPECT_EQ(seen.last, 255);
  EXPECT_GT(learned.chance(), 65'500);
  EXPECT_EQ(learned.count(), 1'023U);
}

TEST(GeneralStepTest, TheLastBitsAreKept) {
  SeenBits seen;
  for (bool bit : {true, false, true}) seen.Learn(bit, 100);
  EXPECT_EQ(seen.last, 0b1101);
  for (int i = 0; i < 7; ++i) seen.Learn(false, 100);
  EXPECT_EQ(seen.last, 0b1000'0000);
  EXPECT_EQ(seen.count, 10);
}

TEST(GeneralStepTest, WeightsLearnFasterAtFirst) {
  EXPECT_EQ(WeightRate(131, 0), 5 * 131);
  EXPECT_EQ(WeightRate(131, 256), 3 * 131);
  EXPECT_EQ(WeightRate(131, kMostUsed), 131);
  // An opinion that was right counts more, and one that was wrong less.
  int32_t force = WeightForce(true, 1U << 15, 131);
  EXPECT_GT(LearnedWeight(0, 256, force), 0);
  EXPECT_LT(LearnedWeight(0, -256, force), 0);
}

}  // namespace
}  // namespace refold
