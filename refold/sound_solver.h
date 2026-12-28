// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Least squares for the models of sound (refold/sound_model.h and
// refold/sound_deep_model.h). Stored data depends on every number in here, and
// on the order in which they are added.
#ifndef REFOLD_SOUND_SOLVER_H_
#define REFOLD_SOUND_SOLVER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/exact_float.h"

namespace refold {

inline constexpr size_t kSolverLanes = 4;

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

// The weights that would have been best for what came so far, where the latest
// counts most. It has up to kMost inputs.
template <class Double, size_t kMost>
class SoundSolver {
 public:
  // What was learned counts `keep` as much after each value, and the weights
  // are solved for after each `solve_every`.
  SoundSolver(size_t count, Double keep, uint32_t solve_every)
      : count_(count),
        keep_(keep),
        rate_(Double(1.0) - keep),
        solve_every_(solve_every) {}

  size_t count() const { return count_; }
  // To be set before Foresee().
  std::span<Double> inputs() { return std::span(inputs_).first(count_); }
  Double Foresee() const {
    return SumOfProducts<kSolverLanes>(
        std::span<const Double>(inputs_).first(count_),
        std::span<const Double>(weights_));
  }
  // `weight` is how much this value counts, and `ridge` a little that keeps
  // weights small where inputs say the same.
  void Learn(Double value, Double weight, Double ridge) {
    Double rate = rate_ * weight;
    for (size_t i = 0; i < count_; ++i) {
      Double part = inputs_[i] * rate;
      Row &row = products_[i];
      // Those beyond i are not used, but full vectors are faster.
      size_t end = i / kSolverLanes * kSolverLanes + kSolverLanes;
      for (size_t j = 0; j < end; ++j) {
        row[j] = row[j] * keep_ + part * inputs_[j];
      }
      values_[i] = values_[i] * keep_ + part * value;
    }
    if (++learned_ % solve_every_ == 0) Solve(ridge);
  }

 private:
  static_assert(kMost % kSolverLanes == 0);
  using Row = std::array<Double, kMost>;

  // By the factors of Cholesky: products_ = factors * its mirror image.
  void Solve(Double ridge) {
    auto sum = [](const Row &some, const Row &others, size_t count) {
      return SumOfProducts<kSolverLanes>(
          std::span<const Double>(some).first(count),
          std::span<const Double>(others));
    };
    for (size_t i = 0; i < count_; ++i) {
      for (size_t j = 0; j < i; ++j) {
        factors_[i][j] =
            (products_[i][j] - sum(factors_[i], factors_[j], j)) * inverses_[j];
      }
      Double square =
          products_[i][i] + ridge - sum(factors_[i], factors_[i], i);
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
  uint32_t solve_every_;
  uint32_t learned_ = 0;
  Row inputs_ = {};
  Row weights_ = {};
  Row values_ = {};
  std::array<Row, kMost> products_ = {};
  std::array<Row, kMost> factors_ = {};
  Row inverses_ = {};
};

}  // namespace refold

#endif  // REFOLD_SOUND_SOLVER_H_
