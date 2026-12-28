// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What foresees the samples of one channel of sound from those before them:
// for sound that is stored as samples (refold/sound_model.h), and for sound
// that is packed already, whose samples say what comes next in it
// (refold/adpcm_model.h).
//
// Stored data depends on every number in here, and on the order in which they
// are added.
#ifndef REFOLD_SOUND_CHANNEL_H_
#define REFOLD_SOUND_CHANNEL_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/exact_float.h"
#include "refold/sound_model.h"
#include "refold/sound_solver.h"
#include "refold/sound_step.h"

namespace refold {

// Which floating point does the work, as SoundNumbers says.
struct ExactSoundNumbers {
  using Float = ExactFloat;
  using Double = ExactDouble;
};
struct SoftSoundNumbers {
  using Float = SoftFloat;
  using Double = SoftDouble;
};

// Samples are looked at in units of 64.
inline constexpr int32_t kSoundUnit = 64;

// What a sample is solved from: those before it, those of the other channel
// around it, and those of each match.
inline constexpr size_t kSoundOwn = 16;
inline constexpr size_t kSoundOtherBefore = 8;
inline constexpr size_t kSoundOtherAfter = 8;
inline constexpr size_t kSoundOther = kSoundOtherBefore + kSoundOtherAfter;
inline constexpr size_t kSoundMatchTaps = 2 * kSoundMatchReach + 1;
inline constexpr size_t kSoundOfMatches = kSoundMatches * kSoundMatchTaps;

// What was learned counts so much after each sample.
inline constexpr std::array<double, kSoundKeeps> kSoundKeepRates = {
    0.998, 0.999, 0.9995, 0.9998};
// A sum of the last kTaps values, each with a weight, which moves with each
// error.
template <class Float, size_t kTaps>
class LongSoundFilter {
 public:
  explicit LongSoundFilter(Float rate)
      : rate_(rate * Float(1.0F / static_cast<float>(kTaps))) {}

  Float Foresee() {
    foreseen_ =
        Clamped(SumOfProducts<kFilterLanes>(std::span<const Float>(Window()),
                                            std::span<const Float>(weights_)),
                Float(-1024.0F), Float(1024.0F));
    return foreseen_;
  }
  void Learn(Float value) {
    Float error = value - foreseen_;
    // The power of the values, of late, and no less than the error's.
    Float power = power_;
    Float least = error * error * Float(0.25F);
    if (power < least) power = least;
    Float step = rate_ * error / (power + Float(1e-4F));
    std::span<const Float, kTaps> window = Window();
    for (size_t i = 0; i < kTaps; ++i) {
      weights_[i] = weights_[i] + step * window[i];
    }
    power_ = power_ + (value * value - power_) * Float(1.0F / 512);
    if (begin_ + kTaps == values_.size()) {
      std::ranges::copy(std::span(values_).template last<kTaps>(),
                        values_.begin());
      begin_ = 0;
    }
    values_[begin_ + kTaps] = value;
    ++begin_;
  }

 private:
  static constexpr size_t kFilterLanes = 16;
  static_assert(kTaps % kFilterLanes == 0);

  std::span<const Float, kTaps> Window() const {
    return std::span(values_).subspan(begin_).template first<kTaps>();
  }

  Float rate_;
  Float foreseen_;
  Float power_;
  std::array<Float, kTaps> weights_ = {};
  // The latest is the last of the window.
  std::array<Float, kTaps + 4096> values_ = {};
  size_t begin_ = 0;
};

// What foresees one channel.
//
// All of it stays finite: inputs are at most 512, and what is foreseen is
// clamped. The solver takes no weights beyond a million. A step of a long
// filter is at most a few hundred, and a chunk has no more than 2^24 of them.
// It is solved from the last kOwn samples, and if kHasMatches is false, matches
// say nothing.
template <class Numbers, size_t kOwn = kSoundOwn, bool kHasMatches = true>
class SoundChannel {
 public:
  using Float = Numbers::Float;
  using Double = Numbers::Double;

  SoundChannel(bool has_other, uint32_t keep)
      : has_other_(has_other),
        solver_(kOwn + kOfMatches + (has_other ? kSoundOther : 0),
                Double(kSoundKeepRates[keep]), /*solve_every=*/32) {
    parts_.fill(Float(1.0F));
  }

  // `own` are the channel's samples up to `at`, and `other` those of the other
  // up to kSoundOtherAfter more; both begin with a margin.
  SoundGuess Foresee(std::span<const Double> own, std::span<const Double> other,
                     size_t at, const SoundMatches &matches) {
    std::span<Double> inputs = solver_.inputs();
    std::ranges::copy(own.subspan(at - kOwn, kOwn), inputs.begin());
    std::span<Double> of_matches = inputs.subspan(kOwn, kOfMatches);
    for (size_t i = 0; i < kOfMatches / kSoundMatchTaps; ++i) {
      std::span<Double> taps =
          of_matches.subspan(i * kSoundMatchTaps, kSoundMatchTaps);
      if (matches[i] == 0) {
        std::ranges::fill(taps, Double());
      } else {
        std::ranges::copy(
            own.subspan(at - matches[i] - kSoundMatchReach, kSoundMatchTaps),
            taps.begin());
      }
    }
    if (has_other_) {
      std::ranges::copy(other.subspan(at - kSoundOtherBefore, kSoundOther),
                        inputs.last(kSoundOther).begin());
    }
    solved_ =
        Clamped(solver_.Foresee().Narrow(), Float(-1024.0F), Float(1024.0F));
    foreseen_ = {long_.Foresee(), middle_.Foresee(), short_.Foresee()};
    Float sum = solved_;
    for (size_t i = 0; i < kFilters; ++i) sum = sum + parts_[i] * foreseen_[i];
    all_ = Clamped(sum, Float(-512.0F), Float(512.0F));
    return SoundGuess(Nearest(all_ * Float(4.0F * kSoundUnit)));
  }

  void Learn(Double value) {
    solver_.Learn(value, Double(1.0), Double(1e-8));
    Float sample = value.Narrow();
    Float rest = sample - solved_;
    long_.Learn(rest);
    rest = rest - foreseen_[0];
    middle_.Learn(rest);
    rest = rest - foreseen_[1];
    short_.Learn(rest);
    // Each part moves by a like step, up or down.
    bool is_more = all_ < sample;
    if (!is_more && !(sample < all_)) return;
    for (size_t i = 0; i < kFilters; ++i) {
      Float slope = is_more ? foreseen_[i] : Float(0.0F) - foreseen_[i];
      squares_[i] = squares_[i] * Float(0.95F) + slope * slope * Float(0.05F);
      parts_[i] =
          Clamped(parts_[i] + Float(0.005F) * slope /
                                  (SquareRoot(squares_[i]) + Float(1e-3F)),
                  Float(-4.0F), Float(4.0F));
    }
  }

 private:
  static constexpr size_t kFilters = 3;
  static constexpr size_t kOfMatches = kHasMatches ? kSoundOfMatches : 0;
  static constexpr size_t kMostInputs = kOwn + kOfMatches + kSoundOther;
  static_assert(kMostInputs % kSolverLanes == 0 &&
                (kOwn + kOfMatches) % kSolverLanes == 0);

  bool has_other_;
  SoundSolver<Double, kMostInputs> solver_;
  LongSoundFilter<Float, 2048> long_{Float(0.1F)};
  LongSoundFilter<Float, 256> middle_{Float(0.06F)};
  LongSoundFilter<Float, 32> short_{Float(0.06F)};
  Float solved_;
  std::array<Float, kFilters> foreseen_ = {};
  Float all_;
  // How much of what each filter says is taken, and how large the steps of that
  // were, squared.
  std::array<Float, kFilters> parts_;
  std::array<Float, kFilters> squares_ = {};
};

}  // namespace refold

#endif  // REFOLD_SOUND_CHANNEL_H_
