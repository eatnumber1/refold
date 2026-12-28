// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/missing_values.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gtest/gtest.h"
#include "refold/sound_values.h"
#include "refold/testonly/fake_sound.h"

namespace refold {
namespace {

// Of a sound that was made `percent` as loud, for each sample.
double BitsOf(size_t frames, int32_t percent) {
  std::vector<uint64_t> counts(SoundValues::Used().size());
  for (int16_t sample : MakeSound({.frames = frames})) {
    ++counts[SoundValues::PlaceOf(
        static_cast<int16_t>(sample * percent / 100))];
  }
  return BitsOfMissingValues(counts) / static_cast<double>(2 * frames);
}

TEST(MissingValuesTest, OnlyThoseMissingForAReasonCount) {
  for (size_t frames : {3'000U, 30'000U, 300'000U}) {
    EXPECT_EQ(BitsOf(frames, 100), 0) << frames;
    EXPECT_EQ(BitsOf(frames, 60), 0) << frames;
  }
  for (int32_t percent : {110, 150, 200, 270}) {
    EXPECT_NEAR(BitsOf(300'000, percent), std::log2(percent / 100.0), 0.05)
        << percent;
  }
}

TEST(MissingValuesTest, TheEndsAreValuesToo) {
  std::vector<uint64_t> counts(SoundValues::Used().size(), 100);
  EXPECT_EQ(BitsOfMissingValues(counts), 0);
  for (size_t i = 0; i < counts.size(); i += 2) counts[i] = 0;
  EXPECT_NEAR(BitsOfMissingValues(counts), 100 * 32'768, 100'000);
  EXPECT_EQ(BitsOfMissingValues({}), 0);
}

}  // namespace
}  // namespace refold
