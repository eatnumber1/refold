// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Foresees numbers from others by least squares, and learns from each number.
// `Float` is as in refold/exact_float.h. Stored data depends on every number in
// here, and on the order in which they are added.
#ifndef REFOLD_JPEG_SOLVER_H_
#define REFOLD_JPEG_SOLVER_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/eight_floats.h"
#include "refold/exact_float.h"

namespace refold {

// Foresees a number as the sum of sixteen others, each times a weight: those
// weights that would have been best for the numbers so far, where the latest
// count most.
//
// What it says has to be clamped before anything else is done with it, as it
// may be no number.
template <class Float>
class JpegSolver {
 public:
  using Inputs = std::array<EightFloats<Float>, 2>;

  JpegSolver() {
    for (size_t i = 0; i < kInputs; ++i) {
      products_[i][i / kEight][i % kEight] = Float(2.0F);
    }
  }

  uint32_t learned() const { return learned_; }
  Float Foresee(const Inputs &inputs) const {
    return (inputs[0] * weights_[0] + inputs[1] * weights_[1]).Sum();
  }
  // All that was learned before counts `keep` times as much from now on.
  void Learn(const Inputs &inputs, Float value, Float keep) {
    for (size_t j = 0; j < 2; ++j) {
      values_[j] = values_[j] * keep + inputs[j] * value;
    }
    for (size_t i = 0; i < kInputs; ++i) {
      Float input = inputs[i / kEight][i % kEight];
      // Those beyond i are not used.
      for (size_t j = 0; j <= i / kEight; ++j) {
        products_[i][j] = products_[i][j] * keep + inputs[j] * input;
      }
    }
    // To solve takes long, and changes little later on.
    ++learned_;
    if (learned_ % (learned_ < 256 ? 8 : learned_ < 2048 ? 32 : 128) == 0)
      Solve();
  }

 private:
  static constexpr size_t kInputs = 2 * kEight;
  using Row = std::array<EightFloats<Float>, 2>;

  static Float At(const Row &row, size_t i) {
    return row[i / kEight][i % kEight];
  }

  // By the factors of Cholesky: products_ = factors * its mirror image.
  void Solve() {
    std::array<std::array<Float, kInputs>, kInputs> factors;
    std::array<Float, kInputs> inverses;
    for (size_t i = 0; i < kInputs; ++i) {
      for (size_t j = 0; j < i; ++j) {
        Float rest = At(products_[i], j);
        for (size_t k = 0; k < j; ++k) {
          rest = rest - factors[i][k] * factors[j][k];
        }
        factors[i][j] = rest * inverses[j];
      }
      // A little more than there is, so that inputs that say the same have
      // small weights and not large ones that cancel out.
      Float rest = At(products_[i], i) * Float(1.002F) + Float(0.3F);
      for (size_t k = 0; k < i; ++k) {
        rest = rest - factors[i][k] * factors[i][k];
      }
      if (!(Float(1e-6F) < rest && rest < Float(1e30F))) return;
      inverses[i] = Float(1.0F) / SquareRoot(rest);
    }
    std::array<Float, kInputs> half;
    for (size_t i = 0; i < kInputs; ++i) {
      Float rest = At(values_, i);
      for (size_t k = 0; k < i; ++k) rest = rest - factors[i][k] * half[k];
      half[i] = rest * inverses[i];
    }
    Row weights;
    for (size_t i = kInputs; i-- > 0;) {
      Float weight = half[i] * inverses[i];
      if (!(Float(-1e9F) < weight && weight < Float(1e9F))) return;
      weights[i / kEight][i % kEight] = weight;
      for (size_t k = 0; k < i; ++k) half[k] = half[k] - factors[i][k] * weight;
    }
    weights_ = weights;
  }

  std::array<Row, kInputs> products_ = {};
  Row values_ = {};
  Row weights_ = {};
  uint32_t learned_ = 0;
};

}  // namespace refold

#endif  // REFOLD_JPEG_SOLVER_H_
