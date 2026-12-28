// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/exact_float.h"
#include "refold/mixing_coder.h"
#include "refold/sound_channel.h"
#include "refold/sound_step.h"

namespace refold {
namespace {

// Codes how wrong the guesses of a channel are.
class DistanceCoder {
 public:
  DistanceCoder(MixingCoder &coder, uint32_t channel)
      : coder_(coder), channel_(channel) {}

  uint32_t late() const { return errors_[0].value(); }

  int32_t Code(const SoundGuess &guess, int32_t sample, uint32_t other_late) {
    uint32_t blend = (3 * errors_[0].value() + 4 * errors_[1].value() +
                      3 * errors_[2].value()) /
                     10;
    uint32_t scale = SoundScaleOf(blend);
    step_bits_ = SoundStepBits(scale);
    std::array<uint32_t, 4> late;
    for (size_t i = 0; i < late.size(); ++i) {
      late[i] = SoundScaleOf(errors_[i].value()) / 2;
    }
    uint32_t other = SoundScaleOf(other_late) / 2;
    uint32_t last = SoundScaleOf(last_ << 6) / 4;
    std::array<uint32_t, kContexts> contexts = {
        scale,
        late[0] << 7 | late[1],
        late[1] << 7 | late[2],
        late[2] << 7 | late[3],
        other << 7 | late[1],
        last << 14 | scale,
        late[0] << 14 | other << 7 | late[2],
        guess.rest() << 14 | scale,
    };
    for (uint32_t i = 0; i < contexts.size(); ++i) {
      // The size of the steps says what a choice is.
      contexts[i] = contexts[i] << 5 | step_bits_;
    }
    set_ = late[0] + 8 > late[2] ? std::min(late[0] + 8 - late[2], 15U) : 0;
    for (uint32_t row = 0; row < kRowsOfNodes; ++row) {
      for (uint32_t i = 0; i < kContexts; ++i) {
        rows_[row][i] = kUnknown;
      }
    }
    contexts_ = contexts;
    SoundDistance distance = CodeSoundDistance(
        *this, SoundDistanceOf(sample, guess.nearest()), step_bits_);
    sample = SoundSampleAt(distance, guess.nearest());
    uint32_t error = guess.ErrorOf(sample);
    for (SoundError &one : errors_) one.Learn(error);
    last_ = error;
    return sample;
  }

  // What CodeSoundDistance asks for.
  bool Bit(bool bit, uint32_t node) {
    std::array<uint32_t, kContexts> cells;
    std::array<uint32_t, kContexts> &row = rows_[node / MixingCoder::kRow];
    if (row[0] == kUnknown) {
      for (uint32_t i = 0; i < kContexts; ++i) {
        row[i] = coder_.Row(channel_ * kRowsOfNodes + node / MixingCoder::kRow,
                            i, contexts_[i]);
      }
    }
    for (size_t i = 0; i < kContexts; ++i) {
      cells[i] = row[i] + node % MixingCoder::kRow;
    }
    return coder_.BitAt(bit, channel_ * kSoundNodes + node, set_, cells);
  }
  uint32_t Plain(uint32_t value, uint32_t count) {
    return coder_.Bits(value, count);
  }

 private:
  static constexpr size_t kContexts = 8;
  static constexpr uint32_t kRowsOfNodes = kSoundNodes / MixingCoder::kRow;
  static constexpr uint32_t kUnknown = 0xFFFF'FFFF;

  MixingCoder &coder_;
  uint32_t channel_;
  std::array<SoundError, 4> errors_ = {
      SoundError(kSoundErrorRates[0]), SoundError(kSoundErrorRates[1]),
      SoundError(kSoundErrorRates[2]), SoundError(kSoundErrorRates[3])};
  uint32_t last_ = 0;
  uint32_t step_bits_ = 0;
  uint32_t set_ = 0;
  std::array<uint32_t, kContexts> contexts_ = {};
  std::array<std::array<uint32_t, kContexts>, kRowsOfNodes> rows_ = {};
};
static_assert(kMostSoundChannels * kSoundNodes <= MixingCoder::kKinds);

constexpr uint32_t kMatchBits = std::bit_width(kMostSoundFrames);

absl::Status Damaged() {
  return absl::DataLossError("A damaged chunk of sound");
}

// The matches of the block at `at`, after those of the one before it.
absl::Status CodeMatches(MixingCoder &coder, size_t at, SoundMatches &matches,
                         const SoundMatches &before) {
  bool is_any = true;
  for (size_t i = 0; i < matches.size(); ++i) {
    if (is_any) is_any = coder.PlainBit(matches[i] != 0);
    if (!is_any) {
      matches[i] = 0;
      continue;
    }
    if (coder.PlainBit(matches[i] == before[i])) {
      matches[i] = before[i];
    } else {
      matches[i] = coder.Bits(matches[i], kMatchBits);
    }
    // Only damaged data says otherwise.
    if (matches[i] <= kSoundMatchReach || matches[i] > at) return Damaged();
  }
  return absl::OkStatus();
}

// Writes the samples, or reads them.
template <class Numbers>
absl::Status Run(MixingCoder *coder, const SoundSettings &settings,
                 size_t channels, std::span<int16_t> samples,
                 std::array<std::vector<float>, kMostSoundChannels> *errors) {
  using Double = Numbers::Double;
  size_t frames = samples.size() / channels;
  // Before the first sample there is silence, as far as anyone looks.
  constexpr size_t kMargin = 32;
  static_assert(kMargin >= kSoundOwn && kMargin >= kSoundOtherBefore &&
                kMargin > kSoundMatchReach);
  struct State {
    State(bool has_other, uint32_t keep, uint32_t index, MixingCoder &out)
        : channel(has_other, keep), distances(out, index) {}
    SoundChannel<Numbers> channel;
    DistanceCoder distances;
    std::vector<Double> values;
    SoundMatches matches = {};
  };
  // If nothing is asked for but the errors, what is written goes nowhere.
  MixingCoder nowhere;
  MixingCoder &to = coder == nullptr ? nowhere : *coder;
  std::vector<std::unique_ptr<State>> states;
  for (uint32_t i = 0; i < channels; ++i) {
    states.push_back(std::make_unique<State>(i > 0, settings.keep, i, to));
    states[i]->values.resize(kMargin + frames + kSoundOtherAfter);
  }
  constexpr Double kPart(1.0 / kSoundUnit);
  auto step = [&](size_t index, size_t frame) -> absl::Status {
    State &state = *states[index];
    size_t at = kMargin + frame;
    if (frame % kSoundBlock == 0) {
      SoundMatches matches = {};
      size_t block = frame / kSoundBlock;
      if (block < settings.matches[index].size()) {
        matches = settings.matches[index][block];
      }
      RETURN_IF_ERROR(CodeMatches(to, frame, matches, state.matches));
      state.matches = matches;
    }
    SoundGuess guess = state.channel.Foresee(state.values, states[0]->values,
                                             at, state.matches);
    int32_t sample = samples[frame * channels + index];
    if (coder != nullptr) {
      sample = state.distances.Code(
          guess, sample, states[channels - 1 - index]->distances.late());
      samples[frame * channels + index] = static_cast<int16_t>(sample);
    } else {
      (*errors)[index].push_back(static_cast<float>(sample - guess.nearest()));
    }
    Double value = Double(FromWhole<typename Numbers::Float>(sample)) * kPart;
    state.values[at] = value;
    state.channel.Learn(value);
    return absl::OkStatus();
  };
  // The second channel comes later, so that it can be foreseen from what the
  // first does next.
  for (size_t frame = 0; frame < frames + kSoundOtherAfter; ++frame) {
    if (frame < frames) RETURN_IF_ERROR(step(0, frame));
    if (channels > 1 && frame >= kSoundOtherAfter) {
      RETURN_IF_ERROR(step(1, frame - kSoundOtherAfter));
    }
  }
  return absl::OkStatus();
}

absl::Status RunWith(
    SoundNumbers numbers, MixingCoder *coder, const SoundSettings &settings,
    size_t channels, std::span<int16_t> samples,
    std::array<std::vector<float>, kMostSoundChannels> *errors) {
  if (channels == 0 || channels > kMostSoundChannels ||
      samples.size() % channels != 0 ||
      samples.size() / channels > kMostSoundFrames ||
      settings.keep >= kSoundKeeps) {
    return absl::InvalidArgumentError("No sound that can be stored");
  }
  if (numbers == SoundNumbers::kSoft) {
    return Run<SoftSoundNumbers>(coder, settings, channels, samples, errors);
  }
  if (!HasExactFloats()) {
    return absl::FailedPreconditionError(
        "This processor's floating point is not set as it has to be");
  }
  return Run<ExactSoundNumbers>(coder, settings, channels, samples, errors);
}

}  // namespace

absl::StatusOr<std::string> WriteSoundChunk(const SoundSettings &settings,
                                            size_t channels,
                                            std::span<const int16_t> samples,
                                            SoundNumbers numbers) {
  MixingCoder coder;
  coder.Bits(settings.keep, 2);
  std::vector<int16_t> copy(samples.begin(), samples.end());
  RETURN_IF_ERROR(RunWith(numbers, &coder, settings, channels, copy, nullptr));
  std::vector<uint8_t> bytes = coder.Finish();
  return std::string(bytes.begin(), bytes.end());
}

absl::StatusOr<std::vector<int16_t>> ReadSoundChunk(std::string_view chunk,
                                                    size_t channels,
                                                    size_t frames,
                                                    SoundNumbers numbers) {
  MixingCoder coder(bedrock::BlobOf(chunk));
  SoundSettings settings = {.keep = coder.Bits(0, 2), .matches = {}};
  if (frames > kMostSoundFrames || channels > kMostSoundChannels) {
    return Damaged();
  }
  std::vector<int16_t> samples(frames * channels);
  RETURN_IF_ERROR(
      RunWith(numbers, &coder, settings, channels, samples, nullptr));
  return samples;
}

absl::StatusOr<std::array<std::vector<float>, kMostSoundChannels>> SoundErrors(
    const SoundSettings &settings, size_t channels,
    std::span<const int16_t> samples) {
  std::array<std::vector<float>, kMostSoundChannels> errors;
  std::vector<int16_t> copy(samples.begin(), samples.end());
  RETURN_IF_ERROR(RunWith(SoundNumbers::kExact, nullptr, settings, channels,
                          copy, &errors));
  return errors;
}

}  // namespace refold
