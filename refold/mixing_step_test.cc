// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mixing_step.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/logits.h"

namespace refold {
namespace {

using ::testing::Each;

int16_t Any16(std::mt19937 &random) { return static_cast<int16_t>(random()); }

TEST(MixingStepTest, MixesEachOpinionByItsWeight) {
  std::mt19937 random(1);
  for (int round = 0; round < 1'000; ++round) {
    MixingOpinions opinions;
    MixingWeights weights;
    int64_t sum = 0;
    for (size_t i = 0; i < kMostOpinions; ++i) {
      // Any place may be empty.
      size_t at = (i * 7 + static_cast<size_t>(round)) % opinions.at.size();
      opinions.at[at] = static_cast<int16_t>(Any16(random) / 16);
      weights.at[at] = Any16(random);
      sum += int64_t{opinions.at[at]} * weights.at[at];
    }
    ASSERT_EQ(Mixed(opinions, weights), sum);
  }
}

TEST(MixingStepTest, TheLargestSumsFit) {
  MixingOpinions opinions;
  MixingWeights weights;
  std::fill_n(opinions.at.begin(), kMostOpinions, int16_t{-2'048});
  std::fill_n(weights.at.begin(), kMostOpinions, int16_t{-32'768});
  EXPECT_EQ(Mixed(opinions, weights), 25 * 2'048 * 32'768);
  std::fill_n(weights.at.begin(), kMostOpinions, int16_t{32'767});
  EXPECT_EQ(Mixed(opinions, weights), -25 * 2'048 * 32'767);
}

// Mixed() cannot overflow if this holds.
TEST(MixingStepTest, EveryOpinionIsSmall) {
  for (int32_t logit = -kLogits / 2; logit < kLogits / 2; ++logit) {
    for (size_t count = 0; count < kMixingRates.slow_part.size(); ++count) {
      for (int16_t part :
           {kMixingRates.slow_part[count], kMixingRates.fast_part[count]}) {
        int16_t opinion = Opinion(static_cast<int16_t>(logit * 16), part);
        ASSERT_LE(std::abs(opinion), std::abs(logit)) << logit << " " << part;
        ASSERT_LE(std::abs(Weighed(opinion, -32'768)), kMostWeighed);
      }
    }
  }
}

// With every error, or one that has the same force.
TEST(MixingStepTest, EveryOpinionMovesItsWeightToTheRightSide) {
  MixingOpinions opinions;
  for (int32_t error = -65'535; error <= 65'535; error += 32) {
    for (int32_t first = -2'048; first < 2'048; first += 32) {
      for (int32_t i = 0; i < 32; ++i) {
        opinions.at[static_cast<size_t>(i)] = static_cast<int16_t>(first + i);
      }
      MixingWeights weights;
      LearnWeights(opinions, error, weights);
      for (size_t i = 0; i < 32; ++i) {
        int64_t product = int64_t{error} * opinions.at[i];
        int32_t move = weights.at[i];
        ASSERT_LE(std::abs(move), 448);
        ASSERT_GE(move * product, 0) << error << " " << opinions.at[i];
      }
    }
  }
}

TEST(MixingStepTest, WeightsMoveByOpinionAndError) {
  std::mt19937 random(1);
  for (int round = 0; round < 1'000; ++round) {
    MixingOpinions opinions;
    MixingWeights weights;
    for (int16_t &opinion : opinions.at) {
      opinion = static_cast<int16_t>(Any16(random) / 16);
    }
    for (int16_t &weight : weights.at) weight = Any16(random);
    MixingWeights before = weights;
    int32_t error = static_cast<int32_t>(random() % 131'071) - 65'535;
    LearnWeights(opinions, error, weights);
    for (size_t i = 0; i < weights.at.size(); ++i) {
      double move = double{7} * error * opinions.at[i] / (1 << 21);
      double wanted = std::clamp(before.at[i] + move, -32'768.0, 32'767.0);
      // The force is rounded too, down.
      ASSERT_LE(std::abs(weights.at[i] - wanted), 1.6)
          << before.at[i] << " by " << opinions.at[i] << " and " << error;
    }
  }
}

TEST(MixingStepTest, WeightsStayAtTheirLimits) {
  MixingOpinions opinions;
  opinions.at.fill(2'047);
  MixingWeights weights;
  for (int i = 0; i < 200; ++i) LearnWeights(opinions, 65'535, weights);
  EXPECT_THAT(weights.at, Each(32'767));
  for (int i = 0; i < 200; ++i) LearnWeights(opinions, -65'535, weights);
  EXPECT_THAT(weights.at, Each(-32'768));
}

TEST(MixingStepTest, ChancesMoveByTheirRates) {
  std::mt19937 random(1);
  for (int round = 0; round < 1'000; ++round) {
    MixingLanes<uint16_t> chances;
    MixingLanes<uint16_t> rates;
    for (uint16_t &chance : chances.at)
      chance = static_cast<uint16_t>(random());
    for (uint16_t &rate : rates.at) rate = static_cast<uint16_t>(random());
    MixingLanes<uint16_t> before = chances;
    bool bit = round % 2 == 0;
    LearnChances(bit, rates, chances);
    for (size_t i = 0; i < kMixingLanes; ++i) {
      uint32_t left = bit ? 65'535U - before.at[i] : before.at[i];
      uint32_t move = left * rates.at[i] / 65'536;
      ASSERT_EQ(chances.at[i], bit ? before.at[i] + move : before.at[i] - move);
    }
  }
}

TEST(MixingStepTest, RatesFallWithTheCount) {
  // A half, then a third and so on, but the fast ones go on.
  EXPECT_EQ(kMixingRates.slow[0], 40'960);
  EXPECT_EQ(kMixingRates.slow[1], 25'206);
  EXPECT_EQ(kMixingRates.slow[255], 255);
  EXPECT_EQ(kMixingRates.fast[0], 32'768);
  EXPECT_EQ(kMixingRates.fast[7], 7'281);
  EXPECT_EQ(kMixingRates.fast[8], 7'000);
  EXPECT_EQ(kMixingRates.fast[255], 7'000);
  // What was never seen says little, and nothing of late.
  EXPECT_EQ(kMixingRates.slow_part[0], 1'024);
  EXPECT_EQ(kMixingRates.fast_part[0], 0);
  EXPECT_EQ(kMixingRates.slow_part[8], 4'096);
  EXPECT_EQ(kMixingRates.fast_part[255], 4'096);
}

}  // namespace
}  // namespace refold
