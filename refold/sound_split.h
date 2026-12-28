// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a sample of sound is written for the deep archive
// (refold/sound_deep_model.h): the samples that it may still be are split in
// two again and again, and each time it is said which part has it. It is apart
// so that it can be proven (refold/core/proof/sound_split_proof.cc).
//
// Stored data depends on every number in here.
#ifndef REFOLD_SOUND_SPLIT_H_
#define REFOLD_SOUND_SPLIT_H_

#include <algorithm>
#include <bit>
#include <cstdint>

#include "refold/sound_step.h"

namespace refold {

// The samples from `low` up to but without `high`. Whoever has it is asked
// whether the sample is `middle` or more.
struct SoundSplit {
  int32_t low = 0;
  int32_t middle = 0;
  int32_t high = 0;
};
// What a choice is, by its place in the order below.
inline constexpr uint32_t kSoundSplitNodes = 64;

// Up to so many steps are of the same size, and each one after them is twice as
// large, so that there are never many.
inline constexpr uint32_t kEvenSoundSteps = 20;

// Which samples it may still be, and what is asked next: first on which side it
// is of what was foreseen, then in which step from there, and then where in
// that step.
class SoundSearch {
 public:
  // `foreseen` is from kLeastSound to kMostSound, and `step_bits` at most
  // kMostSoundStepBits.
  constexpr SoundSearch(int32_t foreseen, uint32_t step_bits)
      : foreseen_(foreseen), size_(int32_t{1} << step_bits) {
    if (foreseen == low_) part_ = Part::kStep;
    Settle();
  }
  // Any that there may be, for the proof.
  template <typename Numbers>
  constexpr explicit SoundSearch(Numbers &numbers)
      : foreseen_(numbers.Whole()),
        size_(numbers.Whole()),
        low_(numbers.Whole()),
        high_(numbers.Whole()),
        steps_(numbers.Natural()),
        level_(numbers.Natural()),
        is_up_(numbers.Bool()),
        was_farther_(numbers.Bool()),
        part_(numbers.Bool()   ? Part::kSide
              : numbers.Bool() ? Part::kStep
                               : Part::kInside) {}

  // What is so of each that there may be.
  constexpr bool IsRight() const {
    if (low_ < kLeastSound || high_ > kMostSound + 1 || low_ >= high_) {
      return false;
    }
    if (steps_ > kEvenSoundSteps || level_ > kMostLevels) return false;
    switch (part_) {
      case Part::kSide:
        return is_up_ && steps_ == 0 && level_ == 0 && low_ < foreseen_ &&
               foreseen_ < high_ && size_ >= 1 &&
               size_ <= int32_t{1} << kMostSoundStepBits;
      case Part::kStep:
        return level_ == 0 && size_ >= 1 && size_ < high_ - low_;
      case Part::kInside:
        return high_ - low_ <= int32_t{1} << (kMostLevels - level_);
    }
    return false;
  }

  constexpr bool is_found() const { return high_ - low_ == 1; }
  // The least that it may be.
  constexpr int32_t low() const { return low_; }
  constexpr int32_t size() const { return high_ - low_; }

  // These only while it is not found.
  constexpr SoundSplit split() const {
    int32_t near = NearSize();
    return {.low = low_,
            .middle = is_up_ ? low_ + near : high_ - near,
            .high = high_};
  }
  constexpr uint32_t node() const {
    uint32_t side = is_up_ ? 0 : 1;
    if (part_ == Part::kSide) return 0;
    if (part_ == Part::kStep) return 2 + 2 * steps_ + side;
    if (level_ == 0) return 44 + 2 * std::min(steps_, 3U) + side;
    if (level_ == 1) {
      return 52 + (steps_ > 0 ? 4 : 0) + (was_farther_ ? 2 : 0) + side;
    }
    return (level_ == 2 ? 60 : 62) + side;
  }
  constexpr void Learn(bool is_upper) {
    int32_t middle = split().middle;
    (is_upper ? low_ : high_) = middle;
    // From what was foreseen.
    bool is_farther = is_upper == is_up_;
    switch (part_) {
      case Part::kSide:
        is_up_ = is_upper;
        part_ = Part::kStep;
        break;
      case Part::kStep:
        if (!is_farther) {
          part_ = Part::kInside;
          break;
        }
        if (steps_ < kEvenSoundSteps) ++steps_;
        if (steps_ == kEvenSoundSteps) size_ *= 2;
        break;
      case Part::kInside:
        was_farther_ = is_farther;
        ++level_;
        break;
    }
    Settle();
  }

 private:
  enum class Part : uint8_t { kSide, kStep, kInside };
  static constexpr uint32_t kMostLevels = 16;

  // How many samples are in the part that is nearer to what was foreseen.
  constexpr int32_t NearSize() const {
    if (part_ == Part::kSide) return foreseen_ - low_;
    if (part_ == Part::kStep) return size_;
    return static_cast<int32_t>(
        std::bit_ceil(static_cast<uint32_t>(high_ - low_)) / 2);
  }
  // The last step may be all that is left.
  constexpr void Settle() {
    if (part_ == Part::kStep && high_ - low_ <= size_) part_ = Part::kInside;
  }

  int32_t foreseen_;
  // Of the next step.
  int32_t size_;
  int32_t low_ = kLeastSound;
  int32_t high_ = kMostSound + 1;
  uint32_t steps_ = 0;
  uint32_t level_ = 0;
  bool is_up_ = true;
  bool was_farther_ = false;
  Part part_ = Part::kSide;
};

// `foreseen` and `step_bits` are as in SoundSearch.
//
// `coder` has Split(is_upper, node, split). It returns what it is given when it
// writes, and what was written when it reads.
template <typename Coder>
constexpr int32_t CodeSoundSample(Coder &coder, int32_t sample,
                                  int32_t foreseen, uint32_t step_bits) {
  SoundSearch search(foreseen, step_bits);
  while (!search.is_found()) {
    SoundSplit split = search.split();
    search.Learn(coder.Split(sample >= split.middle, search.node(), split));
  }
  return search.low();
}

}  // namespace refold

#endif  // REFOLD_SOUND_SPLIT_H_
