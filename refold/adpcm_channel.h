// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes the numbers of 4 bits of one channel of sound that is packed as ADPCM:
// how wrong a simple filter was of each sample, in steps. What each number is
// likely to be follows from the sound before it. The forms that have such
// numbers are in refold/adpcm_model.h and refold/adx_model.h.
//
// Stored data depends on every number in here.
#ifndef REFOLD_ADPCM_CHANNEL_H_
#define REFOLD_ADPCM_CHANNEL_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/exact_float.h"
#include "refold/mixing_coder.h"
#include "refold/sound_channel.h"
#include "refold/sound_model.h"
#include "refold/sound_step.h"

namespace refold {

// The kinds of bits that a MixingCoder has of these numbers are below this.
inline constexpr uint32_t kAdpcmNumberKinds = 16;

// Codes a byte in two rows of contexts, from its highest bit on, with this kind
// of bits and the seven after it.
inline void CodeAdpcmByte(MixingCoder &coder, uint8_t &byte, uint32_t kind,
                          std::span<const uint32_t> contexts) {
  uint32_t node = 1;
  for (uint32_t i = 8; i > 0; --i) {
    std::array<uint32_t, 4> all;
    for (size_t j = 0; j < contexts.size(); ++j) {
      all[j] = contexts[j] << 8 | node;
    }
    bool bit = coder.Bit((byte >> (i - 1) & 1) != 0, kind + 8 - i, 0,
                         std::span(all).first(contexts.size()));
    node = node << 1 | (bit ? 1 : 0);
  }
  byte = static_cast<uint8_t>(node);
}

template <class Numbers>
class AdpcmChannel {
 public:
  // `samples` is how many there will be.
  AdpcmChannel(MixingCoder &coder, size_t samples, bool has_other)
      : coder_(coder),
        channel_(has_other, /*keep=*/0),
        values_(kMargin + samples) {}

  // What a frame says of its numbers.
  struct Frame {
    // One more in a number is so much more in the sample: 1 or more.
    int32_t step = 1;
    // The same as an octave of eight, of any beginning, and what else says how
    // the numbers are, below 256.
    int32_t step_scale = 0;
    uint32_t kind = 0;
  };
  void Begin(const Frame &frame) {
    frame_ = frame;
    most_ = 0;
  }
  // The number with this index in its frame, of which the filter foresaw
  // `foreseen`. `other` is the other channel, if there is one, which has
  // `ahead` samples more: 0 or 1.
  uint32_t Code(uint32_t number, size_t index, int32_t foreseen,
                const AdpcmChannel *other = nullptr, size_t ahead = 0) {
    // SoundChannel looks at samples of the other channel after its own place
    // too. Here only those before it are there, so it is told of a place so far
    // back, and its own samples are moved to meet that.
    constexpr size_t kBack = kSoundOtherAfter;
    std::span<const Double> others;
    if (other != nullptr) {
      others = std::span<const Double>(other->values_).subspan(ahead);
    }
    SoundGuess guess = channel_.Foresee(
        std::span<const Double>(values_).subspan(kBack), others, at_ - kBack,
        /*matches=*/SoundMatches{});
    // The number that would make what was guessed, in 16ths.
    constexpr int32_t kPart = 16;
    int32_t away =
        std::clamp(FloorOf((guess.quarters() - 4 * foreseen) * (kPart / 4)),
                   -10 * kPart, 10 * kPart);
    auto place = static_cast<uint32_t>(away + 10 * kPart);
    std::array<uint32_t, 4> scales;
    for (size_t i = 0; i < scales.size(); ++i) scales[i] = ScaleOf(i);
    auto frame_place = static_cast<uint32_t>(index);
    const std::array<uint32_t, kContexts> contexts = {
        (place + 2) / 4 << 7 | scales[1],
        (place + 1) / 2 << 7 | scales[1] / 3,
        (place + 4) / 8 << 12 | scales[0] / 4 << 6 | scales[2] / 4,
        (place + 2) / 4 << 7 | scales[2],
        (place + 4) / 8 << 8 | frame_.kind,
        (place + 2) / 4 << 12 | last_miss_ << 6 | scales[1] / 6,
        (place + 4) / 8 << 12 | most_ << 8 | frame_place / 2 << 4 |
            scales[1] / 12,
        (place + 4) / 8 << 14 | scales[1] / 4 << 7 | scales[3] / 4,
        scales[0],
    };
    std::array<uint32_t, kContexts> rows;
    for (uint32_t i = 0; i < kContexts; ++i) {
      rows[i] = coder_.Row(kFirstNumber, i, contexts[i]);
    }
    uint32_t set = std::min(scales[1] / 6, MixingCoder::kSets - 1);
    // From the lowest number, -8, on.
    uint32_t value = number ^ 8;
    uint32_t node = 1;
    for (uint32_t i = kNumberBits; i > 0; --i) {
      std::array<uint32_t, kContexts> cells;
      for (size_t j = 0; j < kContexts; ++j) cells[j] = rows[j] + node;
      bool bit = coder_.BitAt((value >> (i - 1) & 1) != 0, kFirstNumber + node,
                              set, cells);
      node = node << 1 | (bit ? 1 : 0);
    }
    value = node & 0xF;
    int32_t wrong = static_cast<int32_t>(value) + kLeastNumber;
    int32_t sample =
        std::clamp(foreseen + wrong * frame_.step, kLeastSound, kMostSound);
    most_ = std::max(most_, static_cast<uint32_t>(wrong < 0 ? -wrong : wrong));
    last_miss_ = static_cast<uint32_t>(
        std::clamp((wrong * kPart - away) / 4, -31, 31) + 32);
    uint32_t error = guess.ErrorOf(sample);
    for (SoundError &one : errors_) one.Learn(error);
    Double heard = Double(FromWhole<typename Numbers::Float>(sample)) *
                   Double(1.0 / kSoundUnit);
    values_[at_++] = heard;
    channel_.Learn(heard);
    last_ = sample;
    return value ^ 8;
  }

  // The sample that the last number made.
  int32_t last() const { return last_; }
  // How large the errors were of late, at one of the rates, as SoundScaleOf has
  // it.
  uint32_t LateScale(size_t rate) const {
    return SoundScaleOf(errors_[rate].value());
  }

 private:
  using Double = Numbers::Double;

  static constexpr size_t kOwn = 16;
  // Before the first sample there is silence.
  static constexpr size_t kMargin = kOwn + kSoundOtherAfter;
  static constexpr size_t kContexts = 9;
  static constexpr uint32_t kNumberBits = 4;
  static constexpr int32_t kLeastNumber = -8;
  static constexpr uint32_t kFirstNumber = 0;
  static constexpr int32_t kScales = 128;

  int32_t FloorOf(int32_t value) const {
    return value >= 0 ? value / frame_.step
                      : -((frame_.step - 1 - value) / frame_.step);
  }
  uint32_t ScaleOf(size_t rate) const {
    auto scale = static_cast<int32_t>(LateScale(rate)) - frame_.step_scale;
    return static_cast<uint32_t>(std::clamp(scale, 0, kScales - 1));
  }

  MixingCoder &coder_;
  SoundChannel<Numbers, kOwn, /*kHasMatches=*/false> channel_;
  std::vector<Double> values_;
  size_t at_ = kMargin;
  Frame frame_;
  int32_t last_ = 0;
  std::array<SoundError, 4> errors_ = {
      SoundError(kSoundErrorRates[0]), SoundError(kSoundErrorRates[1]),
      SoundError(kSoundErrorRates[2]), SoundError(kSoundErrorRates[3])};
  // The largest number of the frame so far, and how far the last one was from
  // what was foreseen.
  uint32_t most_ = 0;
  uint32_t last_miss_ = 0;
};

}  // namespace refold

#endif  // REFOLD_ADPCM_CHANNEL_H_
