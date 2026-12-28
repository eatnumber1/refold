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
#include "refold/sound_step.h"

namespace refold {
namespace {

struct ExactNumbers {
  using Float = ExactFloat;
  using Double = ExactDouble;
};
struct SoftNumbers {
  using Float = SoftFloat;
  using Double = SoftDouble;
};

// Samples are looked at in units of 64.
constexpr int32_t kUnit = 64;

// What a sample is solved from: those before it, those of the other channel
// around it, and those of each match.
constexpr size_t kOwn = 16;
constexpr size_t kOtherBefore = 8;
constexpr size_t kOtherAfter = 8;
constexpr size_t kOther = kOtherBefore + kOtherAfter;
constexpr size_t kMatchTaps = 2 * kSoundMatchReach + 1;
constexpr size_t kOfMatches = kSoundMatches * kMatchTaps;
constexpr size_t kLanes = 4;
constexpr size_t kMostInputs = kOwn + kOther + kOfMatches;
static_assert(kMostInputs % kLanes == 0 && (kOwn + kOfMatches) % kLanes == 0);

// What was learned counts so much after each sample.
constexpr std::array<double, kSoundKeeps> kKeeps = {0.998, 0.999, 0.9995,
                                                    0.9998};
// How often the weights are solved for.
constexpr uint32_t kSolveEvery = 32;

// The sum of the products, in the order that `lanes` numbers added side by side
// have.
template <size_t lanes, class Number>
Number SumOfProducts(std::span<const Number> some,
                     std::span<const Number> others) {
  std::array<Number, lanes> sums = {};
  size_t i = 0;
  for (; i + lanes <= some.size(); i += lanes) {
    for (size_t lane = 0; lane < lanes; ++lane) {
      sums[lane] = sums[lane] + some[i + lane] * others[i + lane];
    }
  }
  Number sum;
  for (Number of_lane : sums) sum = sum + of_lane;
  for (; i < some.size(); ++i) sum = sum + some[i] * others[i];
  return sum;
}

// The weights that would have been best for the samples so far.
template <class Double>
class Solver {
 public:
  Solver(size_t count, Double keep)
      : count_(count), keep_(keep), rate_(Double(1.0) - keep) {}

  std::span<Double> inputs() { return std::span(inputs_).first(count_); }
  Double Foresee() const {
    return SumOfProducts<kLanes>(std::span<const Double>(inputs_).first(count_),
                                 std::span<const Double>(weights_));
  }
  void Learn(Double value) {
    for (size_t i = 0; i < count_; ++i) {
      Double part = inputs_[i] * rate_;
      Row &row = products_[i];
      // Those beyond i are not used, but full vectors are faster.
      size_t end = i / kLanes * kLanes + kLanes;
      for (size_t j = 0; j < end; ++j) {
        row[j] = row[j] * keep_ + part * inputs_[j];
      }
      values_[i] = values_[i] * keep_ + part * value;
    }
    if (++learned_ % kSolveEvery == 0) Solve();
  }

 private:
  using Row = std::array<Double, kMostInputs>;

  // By the factors of Cholesky: products_ = factors * its mirror image.
  void Solve() {
    auto sum = [](const Row &some, const Row &others, size_t count) {
      return SumOfProducts<kLanes>(std::span<const Double>(some).first(count),
                                   std::span<const Double>(others));
    };
    for (size_t i = 0; i < count_; ++i) {
      for (size_t j = 0; j < i; ++j) {
        factors_[i][j] =
            (products_[i][j] - sum(factors_[i], factors_[j], j)) * inverses_[j];
      }
      // A little more than there is, for inputs that say the same.
      Double square =
          products_[i][i] + Double(1e-8) - sum(factors_[i], factors_[i], i);
      if (!(Double(1e-12) < square)) return;
      inverses_[i] = Double(1.0) / SquareRoot(square);
    }
    Row half = {};
    for (size_t i = 0; i < count_; ++i) {
      half[i] = (values_[i] - sum(factors_[i], half, i)) * inverses_[i];
    }
    Row weights = {};
    for (size_t i = count_; i-- > 0;) {
      weights[i] = half[i] * inverses_[i];
      for (size_t j = 0; j < i; ++j) {
        half[j] = half[j] - factors_[i][j] * weights[i];
      }
      if (!(Double(-1e6) < weights[i] && weights[i] < Double(1e6))) return;
    }
    weights_ = weights;
  }

  size_t count_;
  Double keep_;
  Double rate_;
  uint32_t learned_ = 0;
  Row inputs_ = {};
  Row weights_ = {};
  Row values_ = {};
  std::array<Row, kMostInputs> products_ = {};
  std::array<Row, kMostInputs> factors_ = {};
  Row inverses_ = {};
};

// A sum of the last kTaps values, each with a weight, which moves with each
// error.
template <class Float, size_t kTaps>
class LongFilter {
 public:
  explicit LongFilter(Float rate)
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
template <class Numbers>
class Channel {
 public:
  using Float = Numbers::Float;
  using Double = Numbers::Double;

  Channel(bool has_other, uint32_t keep)
      : has_other_(has_other),
        solver_(kOwn + kOfMatches + (has_other ? kOther : 0),
                Double(kKeeps[keep])) {
    parts_.fill(Float(1.0F));
  }

  // `own` are the channel's samples up to `at`, and `other` those of the other
  // up to kOtherAfter more; both begin with a margin.
  SoundGuess Foresee(std::span<const Double> own, std::span<const Double> other,
                     size_t at, const SoundMatches &matches) {
    std::span<Double> inputs = solver_.inputs();
    std::ranges::copy(own.subspan(at - kOwn, kOwn), inputs.begin());
    std::span<Double> of_matches = inputs.subspan(kOwn, kOfMatches);
    for (size_t i = 0; i < kSoundMatches; ++i) {
      std::span<Double> taps = of_matches.subspan(i * kMatchTaps, kMatchTaps);
      if (matches[i] == 0) {
        std::ranges::fill(taps, Double());
      } else {
        std::ranges::copy(
            own.subspan(at - matches[i] - kSoundMatchReach, kMatchTaps),
            taps.begin());
      }
    }
    if (has_other_) {
      std::ranges::copy(other.subspan(at - kOtherBefore, kOther),
                        inputs.last(kOther).begin());
    }
    solved_ =
        Clamped(solver_.Foresee().Narrow(), Float(-1024.0F), Float(1024.0F));
    foreseen_ = {long_.Foresee(), middle_.Foresee(), short_.Foresee()};
    Float sum = solved_;
    for (size_t i = 0; i < kFilters; ++i) sum = sum + parts_[i] * foreseen_[i];
    all_ = Clamped(sum, Float(-512.0F), Float(512.0F));
    return SoundGuess(Nearest(all_ * Float(4.0F * kUnit)));
  }

  void Learn(Double value) {
    solver_.Learn(value);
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

  bool has_other_;
  Solver<Double> solver_;
  LongFilter<Float, 2048> long_{Float(0.1F)};
  LongFilter<Float, 256> middle_{Float(0.06F)};
  LongFilter<Float, 32> short_{Float(0.06F)};
  Float solved_;
  std::array<Float, kFilters> foreseen_ = {};
  Float all_;
  // How much of what each filter says is taken, and how large the steps of that
  // were, squared.
  std::array<Float, kFilters> parts_;
  std::array<Float, kFilters> squares_ = {};
};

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
  static_assert(kMargin >= kOwn && kMargin >= kOtherBefore &&
                kMargin > kSoundMatchReach);
  struct State {
    State(bool has_other, uint32_t keep, uint32_t index, MixingCoder &out)
        : channel(has_other, keep), distances(out, index) {}
    Channel<Numbers> channel;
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
    states[i]->values.resize(kMargin + frames + kOtherAfter);
  }
  constexpr Double kPart(1.0 / kUnit);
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
  for (size_t frame = 0; frame < frames + kOtherAfter; ++frame) {
    if (frame < frames) RETURN_IF_ERROR(step(0, frame));
    if (channels > 1 && frame >= kOtherAfter) {
      RETURN_IF_ERROR(step(1, frame - kOtherAfter));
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
    return Run<SoftNumbers>(coder, settings, channels, samples, errors);
  }
  if (!HasExactFloats()) {
    return absl::FailedPreconditionError(
        "This processor's floating point is not set as it has to be");
  }
  return Run<ExactNumbers>(coder, settings, channels, samples, errors);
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
