// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_deep_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/sound_model.h"
#include "refold/sound_solver.h"
#include "refold/sound_split.h"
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
// Before the first sample there is silence, as far as anyone looks.
constexpr size_t kMargin = 64;

constexpr size_t kMatchTaps = 2 * kSoundMatchReach + 1;

// What makes one model differ from another.
struct Form {
  // How many samples before this one it is solved from.
  size_t own;
  // Whether it is also solved from the like stretches. If not, it copies what
  // it could not foresee of them.
  bool solves_matches;
  // In the second channel, how many samples of the first it is solved from,
  // before this one, and from this one on.
  size_t other_before;
  size_t other_after;
  // The same of what could not be foreseen of the first.
  size_t errors;
  // How much what was learned counts after each sample. Of the first model the
  // writer says it.
  double keep;
  // The filters after it: how long each is, and how fast it learns.
  struct Filter {
    size_t taps;
    float rate;
  };
  std::array<Filter, 4> filters;
};
constexpr size_t kModels = 4;
constexpr size_t kFilters = 4;
constexpr std::array<Form, kModels> kForms = {{
    {.own = 16,
     .solves_matches = true,
     .other_before = 8,
     .other_after = 8,
     .errors = 8,
     .keep = 0,
     .filters = {{{2048, 0.1F}, {256, 0.06F}, {32, 0.06F}, {0, 0}}}},
    {.own = 32,
     .solves_matches = true,
     .other_before = 24,
     .other_after = 8,
     .errors = 8,
     .keep = 0.9998,
     .filters = {{{1024, 0.05F}, {256, 0.03F}, {16, 0.03F}, {0, 0}}}},
    {.own = 16,
     .solves_matches = false,
     .other_before = 8,
     .other_after = 8,
     .errors = 0,
     .keep = 0.999,
     .filters = {{{1280, 0.1F}, {256, 0.12F}, {32, 0.06F}, {4, 0.04F}}}},
    {.own = 24,
     .solves_matches = false,
     .other_before = 8,
     .other_after = 8,
     .errors = 8,
     .keep = 0.9999,
     .filters = {{{4096, 0.07F}, {128, 0.06F}, {16, 0.06F}, {0, 0}}}},
}};
constexpr std::array<double, kSoundKeeps> kKeeps = {0.998, 0.999, 0.9995,
                                                    0.9998};
constexpr size_t kOtherAfter = 8;

constexpr size_t InputsOf(const Form &form, bool has_other) {
  size_t inputs =
      form.own + (form.solves_matches ? kSoundMatches * kMatchTaps : 0);
  if (has_other) {
    inputs += form.other_before + form.other_after + 2 * form.errors;
  }
  return inputs;
}
constexpr size_t kMostInputs = 108;
static_assert(std::ranges::all_of(kForms, [](const Form &form) {
  return InputsOf(form, true) <= kMostInputs && form.own <= kMargin &&
         form.other_before <= kMargin && form.other_after <= kOtherAfter &&
         form.errors <= kOtherAfter;
}));

template <class Float>
Float SizeOf(Float value) {
  return value < Float(0) ? Float(0) - value : value;
}
template <class Float>
Float Larger(Float one, Float other) {
  return one < other ? other : one;
}

// value^(-3/4), of a value above 0.
template <class Float>
Float FallOf(Float value) {
  Float root = SquareRoot(value);
  return Float(1) / (root * SquareRoot(root));
}

template <class Double>
Double Bounded(Double value) {
  return Clamped(value, Double(-1024.0), Double(1024.0));
}

// Weights that are solved for. An error counts less where all are large, so
// that what is loud does not drown what is not.
template <class Double, size_t kMost>
class WeighedSolver {
 public:
  WeighedSolver(size_t count, double keep, uint32_t solve_every)
      : solver_(count, Double(keep), solve_every),
        keep_(keep),
        rate_(Double(1.0) - keep_) {}

  std::span<Double> inputs() { return solver_.inputs(); }
  Double Foresee() { return foreseen_ = Bounded(solver_.Foresee()); }
  Double foreseen() const { return foreseen_; }
  void Learn(Double value) {
    Double error = SizeOf(value - foreseen_);
    late_ = (late_ + error * Double(double{kUnit})) * Double(0.5);
    Double weight = FallOf(late_ + Double(2.0));
    power_ = power_ * keep_ + rate_ * weight * error * error;
    solver_.Learn(value, weight, Double(1e-9) + Double(1.5) * rate_ * power_);
  }

 private:
  SoundSolver<Double, kMost> solver_;
  Double keep_;
  Double rate_;
  Double foreseen_;
  Double late_;
  Double power_;
};

// A sum of the last values, each with a weight, which moves with each error.
template <class Float>
class LongFilter {
 public:
  explicit LongFilter(const Form::Filter &form)
      : taps_(form.taps),
        shares_(taps_),
        weights_(taps_),
        values_(taps_ + kSpare) {
    if (taps_ == 0) return;
    // How loud it is of late, for which the latest value counts most.
    Float all;
    for (size_t i = 0; i < taps_; ++i) {
      shares_[taps_ - 1 - i] =
          FallOf(FromWhole<Float>(static_cast<int32_t>(i + 1)));
      all = all + shares_[taps_ - 1 - i];
    }
    rate_ =
        Float(form.rate) * all / FromWhole<Float>(static_cast<int32_t>(taps_));
  }

  bool is_used() const { return taps_ > 0; }
  Float foreseen() const { return foreseen_; }
  Float Foresee() {
    return foreseen_ = Bounded(SumOfProducts<kLanes>(
               Window(), std::span<const Float>(weights_)));
  }
  void Learn(Float value) {
    Float error = value - foreseen_;
    std::span<const Float> window = Window();
    std::array<Float, kLanes> powers = {};
    for (size_t i = 0; i < taps_; i += kLanes) {
      for (size_t lane = 0; lane < kLanes; ++lane) {
        powers[lane] = powers[lane] +
                       shares_[i + lane] * window[i + lane] * window[i + lane];
      }
    }
    Float power;
    for (Float of_lane : powers) power = power + of_lane;
    Float step = rate_ * error / (Larger(power, error * error) + Float(1e-3F));
    for (size_t i = 0; i < taps_; ++i) {
      weights_[i] = weights_[i] + step * window[i];
    }
    if (begin_ == kSpare) {
      std::ranges::copy(window, values_.begin());
      begin_ = 0;
    }
    values_[begin_ + taps_] = value;
    ++begin_;
  }

 private:
  static constexpr size_t kLanes = 4;
  static constexpr size_t kSpare = 4096;

  // The latest is the last.
  std::span<const Float> Window() const {
    return std::span<const Float>(values_).subspan(begin_, taps_);
  }

  size_t taps_;
  Float rate_;
  Float foreseen_;
  std::vector<Float> shares_;
  std::vector<Float> weights_;
  std::vector<Float> values_;
  size_t begin_ = 0;
};

// Foresees what is left in the second channel from what was left in the first
// around the same place.
template <class Float>
class CrossFilter {
 public:
  static constexpr size_t kTaps = 32;

  Float foreseen() const { return foreseen_; }
  Float Foresee(std::span<const Float, kTaps> values) {
    std::ranges::copy(values, values_.begin());
    return foreseen_ = Bounded(
               SumOfProducts<kSolverLanes>(std::span<const Float>(values),
                                           std::span<const Float>(weights_)));
  }
  void Learn(Float value) {
    Float error = value - foreseen_;
    std::span<const Float> values(values_);
    Float power = Float(0.02F) + Float(0.2F) * error * error +
                  SumOfProducts<kSolverLanes>(values, values);
    Float step = Float(0.1F) * error / power;
    for (size_t i = 0; i < kTaps; ++i) {
      weights_[i] = weights_[i] + step * values[i];
    }
  }

 private:
  std::array<Float, kTaps> values_ = {};
  Float foreseen_;
  std::array<Float, kTaps> weights_ = {};
};

// Foresees what is left from what was left in like stretches. Each has its own
// weights, which begin near those of a copy, so this is right from the first
// sample of a drum that is struck again.
template <class Float>
class Copier {
 public:
  Float foreseen() const { return foreseen_; }
  void Use(const SoundMatches &matches) {
    for (size_t i = 0; i < matches.size(); ++i) {
      backs_[i] = matches[i];
      copies_[i] = nullptr;
      if (backs_[i] <= kReach ||
          backs_[i] + kReach + kMargin > values_.size()) {
        continue;
      }
      auto [known, is_new] = known_.try_emplace(backs_[i]);
      copies_[i] = &known->second;
      if (is_new) copies_[i]->weights[kReach] = Float(0.7F);
      copies_[i]->error = late_;
    }
  }
  Float Foresee() {
    bool is_any = false;
    Float least;
    for (size_t i = 0; i < copies_.size(); ++i) {
      if (copies_[i] == nullptr) continue;
      Copy &copy = *copies_[i];
      copy.foreseen = SumOfProducts<kSolverLanes>(
          Values(i), std::span<const Float>(copy.weights));
      if (!is_any || copy.error < least) least = copy.error;
      is_any = true;
    }
    all_ = Float();
    if (is_any) {
      Float sum;
      Float shares;
      for (Copy *copy : copies_) {
        if (copy == nullptr) continue;
        // Those that were less wrong of late count far more.
        Float share = (least + Float(1e-3F)) / (copy->error + Float(1e-3F));
        share = share * share;
        share = share * share;
        sum = sum + share * copy->foreseen;
        shares = shares + share;
      }
      all_ = sum / shares;
    }
    Float part = Clamped((products_ + Float(0.02F)) / (squares_ + Float(0.02F)),
                         Float(0), Float(1.3F));
    return foreseen_ = Bounded(part * all_);
  }
  void Learn(Float value) {
    // How much of it to take, which is learned most where it was right.
    Float weight = Float(0.02F) / (SizeOf(value - foreseen_) + Float(0.03F));
    squares_ = squares_ * Float(0.98F) + weight * all_ * all_;
    products_ = products_ * Float(0.98F) + weight * all_ * value;
    late_ = late_ + (SizeOf(value) - late_) * kErrorRate;
    for (size_t i = 0; i < copies_.size(); ++i) {
      if (copies_[i] == nullptr) continue;
      Copy &copy = *copies_[i];
      Float error = value - copy.foreseen;
      copy.error = copy.error + (SizeOf(error) - copy.error) * kErrorRate;
      std::span<const Float> values = Values(i);
      Float power = Float(0.02F) + Float(0.2F) * error * error +
                    SumOfProducts<kSolverLanes>(values, values);
      Float step = Float(0.02F) * error / power;
      for (size_t j = 0; j < kTaps; ++j) {
        copy.weights[j] = copy.weights[j] + step * values[j];
      }
    }
    values_.push_back(value);
  }

 private:
  static constexpr size_t kReach = 6;
  static constexpr size_t kTaps = 2 * kReach + 1;
  static constexpr Float kErrorRate{0.03F};
  struct Copy {
    std::array<Float, kTaps> weights = {};
    // How wrong it was of late.
    Float error;
    Float foreseen;
  };

  std::span<const Float> Values(size_t match) const {
    return std::span<const Float>(values_).subspan(
        values_.size() - backs_[match] - kReach, kTaps);
  }

  // All that was left so far.
  std::vector<Float> values_ = std::vector<Float>(kMargin);
  std::map<uint32_t, Copy> known_;
  std::array<uint32_t, kSoundMatches> backs_ = {};
  // Of those in known_, which stay where they are.
  std::array<Copy *, kSoundMatches> copies_ = {};
  Float late_;
  Float all_;
  Float foreseen_;
  Float products_;
  Float squares_;
};

// What is known of a channel, each with kMargin before the first sample.
template <class Float>
struct Known {
  std::vector<int16_t> samples;
  // What could not be foreseen of them.
  std::vector<Float> errors;
};

// In units of kUnit.
template <class Double, class Float>
Double PartOf(Float sample) {
  return Double(sample) * Double(1.0 / kUnit);
}

// All of it stays finite: a sample is at most 512, and all that is foreseen is
// clamped to twice that. The solver takes no weights beyond a million, and a
// step of a filter is at most its rate times 512 / 0.03.
template <class Numbers>
class Model {
 public:
  using Float = Numbers::Float;
  using Double = Numbers::Double;

  Model(const Form &form, bool has_other, double keep)
      : form_(form),
        has_other_(has_other),
        solver_(InputsOf(form, has_other), keep, /*solve_every=*/2) {
    for (const Form::Filter &filter : form.filters) {
      filters_.emplace_back(filter);
    }
    parts_.fill(Float(1.0F));
  }

  void Use(const SoundMatches &matches) {
    matches_ = matches;
    if (!form_.solves_matches) copier_.Use(matches);
  }

  // What the solver alone foresees.
  Double solved() const { return solver_.foreseen(); }

  // The sample at `at` of `own`, whose `other` is the first channel, which is
  // known up to kOtherAfter more.
  Float Foresee(const Known<Float> &own, const Known<Float> &other, size_t at) {
    std::span<Double> inputs = solver_.inputs();
    auto take = [&](const std::vector<int16_t> &from, size_t begin,
                    size_t count) {
      for (size_t i = 0; i < count; ++i) {
        inputs[i] = PartOf<Double>(FromWhole<Float>(from[begin + i]));
      }
      inputs = inputs.subspan(count);
    };
    take(own.samples, at - form_.own, form_.own);
    if (form_.solves_matches) {
      for (uint32_t back : matches_) {
        if (back == 0) {
          std::ranges::fill(inputs.first(kMatchTaps), Double());
          inputs = inputs.subspan(kMatchTaps);
        } else {
          take(own.samples, at - back - kSoundMatchReach, kMatchTaps);
        }
      }
    }
    if (has_other_) {
      take(other.samples, at - form_.other_before,
           form_.other_before + form_.other_after);
      for (size_t i = 0; i < 2 * form_.errors; ++i) {
        inputs[i] = Double(other.errors[at - form_.errors + i]);
      }
    }
    Double all = solver_.Foresee();
    if (!form_.solves_matches) all = all + Double(copier_.Foresee());
    Float sum = all.Narrow();
    for (size_t i = 0; i < kFilters; ++i) {
      if (filters_[i].is_used()) sum = sum + parts_[i] * filters_[i].Foresee();
    }
    if (has_other_) {
      constexpr size_t kTaps = CrossFilter<Float>::kTaps;
      sum = sum + parts_[kFilters] *
                      cross_.Foresee(std::span<const Float>(other.errors)
                                         .subspan(at + kOtherAfter - kTaps)
                                         .template first<kTaps>());
    }
    return all_ = Clamped(sum, Float(-512.0F), Float(512.0F));
  }

  void Learn(Double value) {
    solver_.Learn(value);
    Float rest = (value - solver_.foreseen()).Narrow();
    if (!form_.solves_matches) {
      copier_.Learn(rest);
      rest = rest - copier_.foreseen();
    }
    std::array<Float, kFilters + 1> foreseen = {};
    for (size_t i = 0; i < kFilters; ++i) {
      if (!filters_[i].is_used()) continue;
      foreseen[i] = filters_[i].foreseen();
      filters_[i].Learn(rest);
      rest = rest - foreseen[i];
    }
    if (has_other_) {
      foreseen[kFilters] = cross_.foreseen();
      cross_.Learn(rest);
    }
    // Each part moves by a like step, up or down.
    Float sample = value.Narrow();
    bool is_more = all_ < sample;
    if (!is_more && !(sample < all_)) return;
    for (size_t i = 0; i < foreseen.size(); ++i) {
      Float slope = is_more ? foreseen[i] : Float(0) - foreseen[i];
      squares_[i] = squares_[i] * Float(0.95F) + slope * slope * Float(0.05F);
      parts_[i] =
          Clamped(parts_[i] + Float(0.005F) * slope /
                                  (SquareRoot(squares_[i]) + Float(1e-3F)),
                  Float(-4.0F), Float(4.0F));
    }
  }

 private:
  const Form &form_;
  bool has_other_;
  SoundMatches matches_ = {};
  WeighedSolver<Double, kMostInputs> solver_;
  Copier<Float> copier_;
  std::vector<LongFilter<Float>> filters_;
  CrossFilter<Float> cross_;
  Float all_;
  // How much is taken of what each filter says, and how large the steps of that
  // were, squared.
  std::array<Float, kFilters + 1> parts_;
  std::array<Float, kFilters + 1> squares_ = {};
};

// How wrong something was, over a shorter or longer time, in samples.
template <class Float>
class Errors {
 public:
  Float operator[](size_t i) const { return late_[i]; }
  Float Blend() const {
    return Float(0.3F) * late_[0] + Float(0.4F) * late_[1] +
           Float(0.3F) * late_[2];
  }
  void Learn(Float error) {
    constexpr std::array<Float, 4> kRates = {Float(0.12F), Float(0.03F),
                                             Float(0.006F), Float(0.0008F)};
    for (size_t i = 0; i < late_.size(); ++i) {
      late_[i] = late_[i] + (error - late_[i]) * kRates[i];
    }
  }

 private:
  std::array<Float, 4> late_ = {Float(30.0F), Float(30.0F), Float(30.0F),
                                Float(30.0F)};
};

template <class Float>
uint32_t ScaleOf(Float error) {
  // Nearest() takes no more.
  Float parts =
      Clamped(error * Float(256.0F), Float(0), Float(0x1p+22F) - Float(1.0F));
  return SoundScaleOf(static_cast<uint32_t>(Nearest(parts)));
}

// ln(1 + e^value).
template <class Float>
Float Softplus(Float value) {
  Float one(1.0F);
  if (Float(0) < value)
    return value + Logarithm(one + Exponential(Float(0) - value));
  return Logarithm(one + Exponential(value));
}

// How much likelier the upper part of a split is than the lower one, as a
// logit, if samples lie around `middle` as the logistic distribution has it.
template <class Float>
Float UpperLogit(const SoundSplit &split, Float middle, Float scale) {
  Float half(0.5F);
  auto place = [&](int32_t sample) {
    return (FromWhole<Float>(sample) - half - middle) / scale;
  };
  Float low = place(split.low);
  Float high = place(split.high);
  Float below = FromWhole<Float>(split.middle - split.low) / scale;
  Float above = FromWhole<Float>(split.high - split.middle) / scale;
  Float one(1.0F);
  Float zero(0);
  return Logarithm(one - Exponential(zero - above)) -
         Logarithm(one - Exponential(zero - below)) - below +
         Softplus(zero - low) - Softplus(zero - high);
}

// Codes a channel, sample by sample.
template <class Numbers>
class Channel {
 public:
  using Float = Numbers::Float;
  using Double = Numbers::Double;

  Channel(DeepCoder<Float> &coder, uint32_t index, uint32_t keep, size_t frames)
      : coder_(coder), kind_(index * kKinds) {
    for (size_t i = 0; i < kModels; ++i) {
      models_.push_back(std::make_unique<Model<Numbers>>(
          kForms[i], index > 0, i == 0 ? kKeeps[keep] : kForms[i].keep));
    }
    known_.samples.resize(kMargin + frames + kOtherAfter);
    known_.errors.resize(kMargin + frames + kOtherAfter);
  }

  const Known<Float> &known() const { return known_; }
  // How wrong it was of late.
  Float late() const { return errors_[kModels][0]; }

  // The matches of the block at `at`. False if they cannot be.
  bool Match(size_t at, SoundMatches matches) {
    bool is_any = true;
    for (uint32_t i = 0; i < matches.size(); ++i) {
      uint32_t &match = matches[i];
      if (is_any) is_any = PlainBit(match != 0, i);
      if (!is_any) {
        match = 0;
        continue;
      }
      if (PlainBit(match == matches_[i], 4 + i)) {
        match = matches_[i];
      } else {
        uint32_t read = 0;
        for (uint32_t bit = kMatchBits; bit-- > 0;) {
          read = read << 1 | (PlainBit((match >> bit & 1) != 0, 8) ? 1U : 0U);
        }
        match = read;
      }
      // Only damaged data says otherwise.
      if (match <= kSoundMatchReach || match > at) return false;
    }
    matches_ = matches;
    for (auto &model : models_) model->Use(matches);
    return true;
  }

  int32_t Code(int32_t sample, size_t frame, const Channel &other) {
    size_t at = kMargin + frame;
    // Units of one sample from here on.
    constexpr Float kOne(static_cast<float>(kUnit));
    std::array<Float, kModels> foreseen;
    std::span<Double> inputs = mix_.inputs();
    for (size_t i = 0; i < kModels; ++i) {
      Float of_model = models_[i]->Foresee(known_, other.known_, at);
      foreseen[i] = of_model * kOne;
      inputs[i] = Double(of_model);
      inputs[kModels + i] = models_[i]->solved();
    }
    Float all =
        Clamped(mix_.Foresee().Narrow() * kOne, FromWhole<Float>(kLeastSound),
                FromWhole<Float>(kMostSound));
    int32_t nearest = Nearest(all);
    SetContexts(foreseen, all, nearest, other.late());

    sample = CodeSoundSample(*this, sample, nearest, step_bits_);

    Float is(FromWhole<Float>(sample));
    for (size_t i = 0; i < kModels; ++i) {
      errors_[i].Learn(SizeOf(is - foreseen[i]));
    }
    errors_[kModels].Learn(SizeOf(is - all));
    last_ = SizeOf(is - FromWhole<Float>(nearest));
    Double value = PartOf<Double>(is);
    known_.samples[at] = static_cast<int16_t>(sample);
    known_.errors[at] = (is - all) * Float(1.0F / kUnit);
    for (auto &model : models_) model->Learn(value);
    mix_.Learn(value);
    return sample;
  }

  // What CodeSoundSample asks for.
  bool Split(bool is_upper, uint32_t node, const SoundSplit &split) {
    std::array<Float, kModels + 1> opinions;
    for (size_t i = 0; i < opinions.size(); ++i) {
      // The coder learns faster from larger ones.
      opinions[i] = Float(3.0F) * UpperLogit(split, middles_[i], scales_[i]);
    }
    return coder_.Bit(is_upper, kind_ + node, set_, contexts_, opinions);
  }

 private:
  static constexpr uint32_t kKinds = kSoundSplitNodes + 16;
  static_assert(kMostSoundChannels * kKinds <= DeepCoder<Float>::kKinds);
  static_assert(kModels + 1 <= DeepCoder<Float>::kMostOpinions);
  static constexpr uint32_t kMatchBits = std::bit_width(kMostSoundFrames);

  bool PlainBit(bool bit, uint32_t which) {
    return coder_.Bit(bit, kind_ + kSoundSplitNodes + which, 0, {});
  }

  void SetContexts(const std::array<Float, kModels> &foreseen, Float all,
                   int32_t nearest, Float other_late) {
    const Errors<Float> &errors = errors_[kModels];
    uint32_t scale = ScaleOf(errors.Blend());
    step_bits_ = SoundStepBits(scale);
    std::array<uint32_t, 4> late;
    for (size_t i = 0; i < late.size(); ++i) {
      late[i] = ScaleOf(errors[i]) / 2;
    }
    Float apart;
    for (Float of_model : foreseen) apart = apart + SizeOf(of_model - all);
    uint32_t doubt = ScaleOf(apart * Float(0.25F)) / 2;
    uint32_t other = ScaleOf(other_late) / 2;
    uint32_t last = ScaleOf(last_) / 4;
    auto rest = static_cast<uint32_t>(
        Nearest((all - FromWhole<Float>(nearest)) * Float(3.9F)) + 2);
    contexts_ = {
        scale,
        late[0] << 7 | late[1],
        late[1] << 7 | late[2],
        late[2] << 7 | late[3],
        other << 7 | late[1],
        last << 14 | scale,
        doubt << 14 | scale,
        rest << 14 | scale,
    };
    for (uint32_t &context : contexts_) {
      // The size of the steps says what a choice is.
      context = context << 5 | step_bits_;
    }
    // Whether errors grow or fall.
    set_ = late[0] + 8 > late[2] ? std::min(late[0] + 8 - late[2], 15U) : 0;
    // The scale of a logistic distribution is its mean distance by 2 ln 2.
    constexpr Float kScale(0.721F);
    constexpr Float kLeast(0.15F);
    for (size_t i = 0; i <= kModels; ++i) {
      middles_[i] = i < kModels ? foreseen[i] : all;
      scales_[i] = Larger(errors_[i].Blend(), kLeast) * kScale;
    }
  }

  DeepCoder<Float> &coder_;
  uint32_t kind_;
  std::vector<std::unique_ptr<Model<Numbers>>> models_;
  // Of what the models say, and their solvers alone.
  WeighedSolver<Double, 2 * kModels> mix_ =
      WeighedSolver<Double, 2 * kModels>(2 * kModels, 0.9995,
                                         /*solve_every=*/1);
  Known<Float> known_;
  SoundMatches matches_ = {};
  // Of each model, and of what is made of them.
  std::array<Errors<Float>, kModels + 1> errors_;
  Float last_;
  // For the choices of one sample.
  uint32_t step_bits_ = 0;
  uint32_t set_ = 0;
  std::array<uint32_t, 8> contexts_ = {};
  std::array<Float, kModels + 1> middles_ = {};
  std::array<Float, kModels + 1> scales_ = {};
};

absl::Status Damaged() {
  return absl::DataLossError("A damaged chunk of sound");
}

// 128 MiB for all but short sounds, which cannot fill it.
constexpr uint32_t kMostTableBits = 23;
constexpr uint32_t TableBits(size_t samples) {
  return std::min(static_cast<uint32_t>(std::bit_width(samples)) + 7,
                  kMostTableBits);
}

// Writes the samples, or reads them.
template <class Numbers>
absl::Status Run(DeepCoder<typename Numbers::Float> &coder,
                 const SoundSettings &settings, size_t channels,
                 std::span<int16_t> samples) {
  size_t frames = samples.size() / channels;
  uint32_t keep = 0;
  for (uint32_t bit = 0; bit < 2; ++bit) {
    if (coder.Bit((settings.keep >> bit & 1) != 0, 255, 0, {})) {
      keep |= 1U << bit;
    }
  }
  std::vector<std::unique_ptr<Channel<Numbers>>> states;
  for (uint32_t i = 0; i < channels; ++i) {
    states.push_back(
        std::make_unique<Channel<Numbers>>(coder, i, keep, frames));
  }
  auto step = [&](size_t index, size_t frame) {
    Channel<Numbers> &state = *states[index];
    if (frame % kSoundBlock == 0) {
      SoundMatches matches = {};
      size_t block = frame / kSoundBlock;
      if (block < settings.matches[index].size()) {
        matches = settings.matches[index][block];
      }
      if (!state.Match(frame, matches)) return false;
    }
    int16_t &sample = samples[frame * channels + index];
    sample = static_cast<int16_t>(
        state.Code(sample, frame, *states[channels - 1 - index]));
    return true;
  };
  // The second channel comes later, so that it can be foreseen from what the
  // first does next.
  for (size_t frame = 0; frame < frames + kOtherAfter; ++frame) {
    if (frame < frames && !step(0, frame)) return Damaged();
    if (channels > 1 && frame >= kOtherAfter && !step(1, frame - kOtherAfter)) {
      return Damaged();
    }
  }
  return absl::OkStatus();
}

template <class Numbers>
absl::StatusOr<std::string> Write(const SoundSettings &settings,
                                  size_t channels,
                                  std::span<const int16_t> samples) {
  DeepCoder<typename Numbers::Float> coder(TableBits(samples.size()));
  std::vector<int16_t> copy(samples.begin(), samples.end());
  RETURN_IF_ERROR(Run<Numbers>(coder, settings, channels, copy));
  std::vector<uint8_t> bytes = coder.Finish();
  return std::string(bytes.begin(), bytes.end());
}

template <class Numbers>
absl::StatusOr<std::vector<int16_t>> Read(std::string_view chunk,
                                          size_t channels, size_t frames) {
  DeepCoder<typename Numbers::Float> coder(bedrock::BlobOf(chunk),
                                           TableBits(frames * channels));
  std::vector<int16_t> samples(frames * channels);
  RETURN_IF_ERROR(Run<Numbers>(coder, {}, channels, samples));
  return samples;
}

absl::Status CheckFloats(SoundNumbers numbers) {
  if (numbers == SoundNumbers::kSoft || HasExactFloats()) {
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      "This processor's floating point is not set as it has to be");
}

}  // namespace

absl::StatusOr<std::string> WriteDeepSoundChunk(
    const SoundSettings &settings, size_t channels,
    std::span<const int16_t> samples, SoundNumbers numbers) {
  if (channels == 0 || channels > kMostSoundChannels ||
      samples.size() % channels != 0 ||
      samples.size() / channels > kMostSoundFrames ||
      settings.keep >= kSoundKeeps) {
    return absl::InvalidArgumentError("No sound that can be stored");
  }
  RETURN_IF_ERROR(CheckFloats(numbers));
  return numbers == SoundNumbers::kSoft
             ? Write<SoftNumbers>(settings, channels, samples)
             : Write<ExactNumbers>(settings, channels, samples);
}

absl::StatusOr<std::vector<int16_t>> ReadDeepSoundChunk(std::string_view chunk,
                                                        size_t channels,
                                                        size_t frames,
                                                        SoundNumbers numbers) {
  if (channels == 0 || channels > kMostSoundChannels ||
      frames > kMostSoundFrames) {
    return Damaged();
  }
  RETURN_IF_ERROR(CheckFloats(numbers));
  return numbers == SoundNumbers::kSoft
             ? Read<SoftNumbers>(chunk, channels, frames)
             : Read<ExactNumbers>(chunk, channels, frames);
}

}  // namespace refold
