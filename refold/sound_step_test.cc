// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every distance of a sample in steps of every size, which the proof leaves to
// this (refold/core/proof/sound_step_proof.cc).
#include "refold/sound_step.h"

#include <array>
#include <cstddef>
#include <cstdint>

#include "gtest/gtest.h"

namespace refold {
namespace {

// Keeps the choices that it is given, and gives them back.
class Tape {
 public:
  void Rewind() {
    end_ = next_;
    next_ = 0;
    reads_ = true;
  }
  // Whether all was asked for as it was given, and nothing is left.
  bool is_right() const { return is_right_ && next_ == end_; }

  bool Bit(bool bit, uint32_t node) {
    is_right_ &= node < kSoundNodes;
    return Take({.value = bit ? 1U : 0U, .asked = node}) != 0;
  }
  uint32_t Plain(uint32_t value, uint32_t count) {
    is_right_ &= count <= kMostSoundStepBits;
    return Take(
        {.value = value & ((1U << count) - 1), .asked = kSoundNodes + count});
  }

 private:
  struct Choice {
    uint32_t value = 0;
    uint32_t asked = 0;
  };

  uint32_t Take(const Choice &choice) {
    if (!reads_) {
      choices_.at(next_++) = choice;
      return choice.value;
    }
    const Choice &given = choices_.at(next_++);
    is_right_ &= given.asked == choice.asked;
    return given.value;
  }

  std::array<Choice, 1 + kMostSoundSteps + 3> choices_ = {};
  size_t next_ = 0;
  size_t end_ = 0;
  bool reads_ = false;
  bool is_right_ = true;
};

bool IsSame(const SoundDistance &one, const SoundDistance &other) {
  return one.is_less == other.is_less && one.away == other.away;
}

TEST(SoundStepTest, EveryDistanceComesBack) {
  for (uint32_t step_bits = 0; step_bits <= kMostSoundStepBits; ++step_bits) {
    for (uint32_t i = 0; i < 2U << kSoundDistanceBits; ++i) {
      SoundDistance distance = {.is_less = (i & 1) != 0, .away = i / 2};
      Tape tape;
      SoundDistance written = CodeSoundDistance(tape, distance, step_bits);
      ASSERT_TRUE(IsSame(written, distance)) << step_bits << " " << i;
      tape.Rewind();
      // The reader does not know it.
      SoundDistance read = CodeSoundDistance(tape, {}, step_bits);
      ASSERT_TRUE(IsSame(read, distance)) << step_bits << " " << i;
      ASSERT_TRUE(tape.is_right()) << step_bits << " " << i;
    }
  }
}

}  // namespace
}  // namespace refold
