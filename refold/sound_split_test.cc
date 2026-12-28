// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_split.h"

#include <cstdint>

#include "gtest/gtest.h"
#include "refold/sound_step.h"

namespace refold {
namespace {

// Counts how often it is asked.
class Counter {
 public:
  bool Split(bool is_upper, uint32_t /*node*/, const SoundSplit & /*split*/) {
    ++count_;
    return is_upper;
  }
  uint32_t count() const { return count_; }

 private:
  uint32_t count_ = 0;
};

// That it comes back is proven (refold/core/proof/sound_split_proof.cc).
TEST(SoundSplitTest, WhatIsNearTakesFewChoices) {
  Counter near;
  EXPECT_EQ(CodeSoundSample(near, 101, 100, 0), 101);
  // The side, that it is beyond the first step, and not beyond the second.
  EXPECT_EQ(near.count(), 3U);
}

TEST(SoundSplitTest, NoSampleTakesMany) {
  for (uint32_t step_bits = 0; step_bits <= kMostSoundStepBits; ++step_bits) {
    for (int32_t foreseen : {kLeastSound, -1, 0, 1'000, kMostSound}) {
      for (int32_t sample = kLeastSound; sample <= kMostSound; sample += 5) {
        Counter counter;
        ASSERT_EQ(CodeSoundSample(counter, sample, foreseen, step_bits),
                  sample);
        ASSERT_LE(counter.count(), 1 + kEvenSoundSteps + 2 * 16);
      }
    }
  }
}

}  // namespace
}  // namespace refold
