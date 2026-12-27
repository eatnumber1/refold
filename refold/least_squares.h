// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Foresees a number as the sum of some others, each times a weight, and learns
// from each number that came after all the weights that would have been best
// for those so far (recursive least squares, solved again now and then).
//
// `Float` is ExactFloat or SoftFloat (refold/exact_float.h). Whoever uses
// ExactFloat has to ask HasExactFloats() first, on the same thread. Stored data
// depends on every number in here, and on the order in which they are added.
#ifndef REFOLD_LEAST_SQUARES_H_
#define REFOLD_LEAST_SQUARES_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/exact_float.h"

namespace refold {

template <class Float, size_t kInputs>
class LeastSquares {
 public:
  using Inputs = std::array<Float, kInputs>;

  // 0 as long as little was learned. Inputs that are too large may make it no
  // number, whose bits are not the same everywhere: so the caller has to clamp
  // it before anything else.
  Float Foresee(const Inputs &inputs) const {
    Float sum;
    for (size_t i = 0; i < kInputs; ++i) sum = sum + weights_[i] * inputs[i];
    return sum;
  }

  // That `value` came with these. All that was learned before counts `keep`
  // times as much from now on, which is a little less than 1. Inputs and values
  // should not be beyond some thousands. Once a sum is not finite, the weights
  // stay as they are for good.
  void Learn(const Inputs &inputs, Float value, Float keep) {
    for (size_t i = 0; i < kInputs; ++i) {
      values_[i] = values_[i] * keep + inputs[i] * value;
      for (size_t j = 0; j <= i; ++j) {
        products_[i][j] = products_[i][j] * keep + inputs[i] * inputs[j];
      }
    }
    // To solve takes long, and changes little later on.
    ++count_;
    if (count_ % (count_ < kOften ? 16 : 128) == 0) Solve();
  }

 private:
  static constexpr uint32_t kOften = 256;

  // By the factors of Cholesky: products_ = factors * its mirror image.
  void Solve() {
    std::array<Inputs, kInputs> factors;
    for (size_t i = 0; i < kInputs; ++i) {
      for (size_t j = 0; j < i; ++j) {
        factors[i][j] =
            Less(products_[i][j], factors[i], factors[j], j) / factors[j][j];
      }
      // A little more than there is, so that inputs that say the same have
      // small weights and not large ones that cancel out.
      Float square = Less(products_[i][i] * Float(1.002F) + Float(0.5F),
                          factors[i], factors[i], i);
      // The rounding was too much, or the sums are not finite.
      if (!(Float(1e-6F) < square && square < Float(1e30F))) return;
      factors[i][i] = SquareRoot(square);
    }
    Inputs half;
    for (size_t i = 0; i < kInputs; ++i) {
      half[i] = Less(values_[i], factors[i], half, i) / factors[i][i];
    }
    Inputs weights;
    for (size_t i = kInputs; i-- > 0;) {
      Float rest = half[i];
      for (size_t j = i + 1; j < kInputs; ++j) {
        rest = rest - factors[j][i] * weights[j];
      }
      weights[i] = rest / factors[i][i];
      if (!(Float(-1e9F) < weights[i] && weights[i] < Float(1e9F))) return;
    }
    weights_ = weights;
  }

  // `value` less the products of the first `count` of both.
  static Float Less(Float value, const Inputs &some, const Inputs &others,
                    size_t count) {
    for (size_t i = 0; i < count; ++i) value = value - some[i] * others[i];
    return value;
  }

  // Of each two inputs, and of each input and the value: the sums of their
  // products. Those with j > i are not used.
  std::array<Inputs, kInputs> products_ = {};
  Inputs values_ = {};
  Inputs weights_ = {};
  uint32_t count_ = 0;
};

}  // namespace refold

#endif  // REFOLD_LEAST_SQUARES_H_
