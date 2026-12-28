// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_fit.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "refold/sensor_model.h"
#include "refold/sensor_step.h"

namespace refold {
namespace {

// The weights that make the sum of squared errors the least, by the normal
// equations.
template <size_t kTerms>
class LeastSquares {
 public:
  void Add(const std::array<double, kTerms> &terms, double value,
           double importance) {
    for (size_t i = 0; i < kTerms; ++i) {
      double term = terms[i] * importance;
      values_[i] += term * value;
      std::array<double, kTerms> &row = products_[i];
      for (size_t j = 0; j <= i; ++j) row[j] += term * terms[j];
    }
  }

  // nullopt if there were too few samples to say. Works in place, once.
  std::optional<std::array<double, kTerms>> Solve() {
    // Without this, terms that are always alike have no one answer.
    for (size_t i = 0; i < kTerms; ++i) {
      products_[i][i] = products_[i][i] * (1 + 1e-6) + 1e-2;
    }
    // Cholesky's.
    for (size_t i = 0; i < kTerms; ++i) {
      for (size_t j = 0; j <= i; ++j) {
        double sum = products_[i][j];
        for (size_t k = 0; k < j; ++k) sum -= products_[i][k] * products_[j][k];
        if (i != j) {
          products_[i][j] = sum / products_[j][j];
        } else if (sum > 1e-12) {
          products_[i][i] = std::sqrt(sum);
        } else {
          return std::nullopt;
        }
      }
    }
    std::array<double, kTerms> answer = values_;
    for (size_t i = 0; i < kTerms; ++i) {
      for (size_t k = 0; k < i; ++k) answer[i] -= products_[i][k] * answer[k];
      answer[i] /= products_[i][i];
    }
    for (size_t i = kTerms; i-- > 0;) {
      for (size_t k = i + 1; k < kTerms; ++k) {
        answer[i] -= products_[k][i] * answer[k];
      }
      answer[i] /= products_[i][i];
    }
    return answer;
  }

 private:
  std::array<std::array<double, kTerms>, kTerms> products_ = {};
  std::array<double, kTerms> values_ = {};
};

int32_t Rounded(double value, double most) {
  // Also right for what is not a number.
  if (!(value > -most)) return static_cast<int32_t>(-most);
  return static_cast<int32_t>(std::lround(std::min(value, most)));
}

// The sums for the weights of one set and colour.
template <bool kHasLenses>
struct Sums {
  static constexpr size_t kTerms =
      kSensorNeighbours + (kHasLenses ? kLensNeighbours : 0) + 1;
  LeastSquares<kTerms> samples;
  LeastSquares<kSensorScaleTerms> errors;
};

template <bool kHasLenses>
void See(const SensorPlace &place, Sums<kHasLenses> &sums) {
  // In samples.
  // A scale far less than the noise of the light is one that was badly fitted,
  // and its samples would count for more than all others.
  double scale = std::max({place.scale / 4.0, 0.25, place.noise / 32.0});
  double error = place.error / 4.0;
  {
    std::array<double, Sums<kHasLenses>::kTerms> terms;
    auto lens = std::ranges::copy(place.neighbours, terms.begin()).out;
    if constexpr (kHasLenses) std::ranges::copy(place.lens, lens);
    terms.back() = 1;
    // Where much noise is to be expected a sample says little, and an outlier
    // less.
    sums.samples.Add(terms, place.sample - place.guess,
                     1 / (scale * scale + 0.3 * error * error + 0.1));
  }
  std::array<double, kSensorScaleTerms> terms;
  std::ranges::copy(place.errors, terms.begin());
  terms[kSensorErrors] = place.noise;
  terms[kSensorErrors + 1] = 16;
  sums.errors.Add(terms, std::min<double>(place.error, 32 * scale),
                  1 / (scale * scale));
}

// Takes the answers that a model can have; for others it keeps what it has.
template <bool kHasLenses>
void Take(Sums<kHasLenses> &sums, bool with_errors, SensorWeights &weights) {
  constexpr double kMost = std::numeric_limits<int16_t>::max();
  SensorWeights better = weights;
  if (auto answer = sums.samples.Solve(); answer.has_value()) {
    constexpr double kOne = 1 << kSensorWeightBits;
    for (size_t i = 0; i < kSensorNeighbours; ++i) {
      better.samples[i] =
          static_cast<int16_t>(Rounded((*answer)[i] * kOne, kMost));
    }
    if constexpr (kHasLenses) {
      for (size_t i = 0; i < kLensNeighbours; ++i) {
        better.lens[i] = static_cast<int16_t>(
            Rounded((*answer)[kSensorNeighbours + i] * kOne, kMost));
      }
    }
    better.more = Rounded(answer->back() * kOne, 1 << 26);
    if (better.AreSound()) weights = better;
  }
  if (!with_errors) return;
  better = weights;
  if (auto answer = sums.errors.Solve(); answer.has_value()) {
    constexpr double kOne = 1 << kSensorScaleBits;
    for (size_t i = 0; i < kSensorScaleTerms; ++i) {
      better.errors[i] =
          static_cast<int16_t>(Rounded((*answer)[i] * kOne, kMost));
    }
    if (better.AreSound()) weights = better;
  }
}

template <bool kHasLenses>
std::optional<SensorModel> Fit(size_t width,
                               std::span<const uint16_t> samples) {
  SensorModel model = {.has_lenses = kHasLenses};
  uint32_t all = 0;
  for (uint16_t sample : samples) all |= sample;
  if (all != 0) model.zeros = static_cast<uint32_t>(std::countr_zero(all));
  if (all >> model.zeros > uint32_t{kMostSensorSample}) return std::nullopt;

  {
    // The darkest samples but for a few.
    std::vector<uint16_t> some;
    for (size_t i = 0; i < samples.size(); i += 13) some.push_back(samples[i]);
    if (some.empty()) return model;
    auto dark = some.begin() + static_cast<ptrdiff_t>(some.size() / 200);
    std::ranges::nth_element(some, dark);
    model.black = *dark >> model.zeros;
  }

  // At first an error is as large as the noise and those next to it say.
  for (auto &set : model.weights) {
    for (SensorWeights &weights : set) {
      constexpr int16_t kOne = 1 << kSensorScaleBits;
      weights.errors[6] = kOne / 4;
      weights.errors[kSensorErrors] = kOne / 8;
      weights.errors[kSensorErrors + 1] = kOne / 16;
    }
  }
  model.limits.fill(std::numeric_limits<int32_t>::max());

  // Each round needs what the one before it found: the first has no classes,
  // and the second no good scales. One of so many samples is looked at: more
  // would say little that is new.
  constexpr std::array<size_t, 3> kEvery = {11, 7, kHasLenses ? 5 : 3};
  for (size_t round = 0; round < kEvery.size(); ++round) {
    std::vector<Sums<kHasLenses>> sums(model.weights.size() * kSensorColours);
    std::vector<int32_t> unrests;
    VisitSensorSamples(
        model, width, samples, kEvery[round], [&](const SensorPlace &place) {
          See(place, sums[place.set * kSensorColours + place.colour]);
          if (place.set < kSensorClasses) {
            unrests.push_back(place.unrest);
          }
        });
    for (size_t i = 0; i < sums.size(); ++i) {
      Take(sums[i], round > 0,
           model.weights[i / kSensorColours][i % kSensorColours]);
    }
    if (round == 0) {
      for (size_t i = 1; i < kSensorClasses; ++i) {
        model.weights[i] = model.weights[0];
      }
    }
    if (round + 1 == kEvery.size() || unrests.empty()) continue;
    // Each class has 6 of 10 samples that the ones before it left.
    std::ranges::sort(unrests);
    double left = 1;
    for (int32_t &limit : model.limits) {
      left *= 0.4;
      limit = unrests[static_cast<size_t>(
          static_cast<double>(unrests.size() - 1) * (1 - left))];
    }
  }
  return model;
}

}  // namespace

std::optional<SensorModel> FitSensorModel(size_t width,
                                          std::span<const uint16_t> samples,
                                          bool has_lenses) {
  return has_lenses ? Fit<true>(width, samples) : Fit<false>(width, samples);
}

}  // namespace refold
