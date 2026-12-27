// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A neural network that begins with nothing and learns from every bit: one
// hidden layer, with an offset of its own for each place that a bit can be at,
// and an output for each question that is asked there. Its answer is an opinion
// for DeepCoder (refold/deep_coder.h).
//
// `Float` is ExactFloat or SoftFloat (refold/exact_float.h). Whoever uses
// ExactFloat has to ask HasExactFloats() first, on the same thread. Stored data
// depends on every number in here, and on the order in which they are added.
#ifndef REFOLD_SMALL_NETWORK_H_
#define REFOLD_SMALL_NETWORK_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/exact_float.h"

namespace refold {

template <class Float>
class SmallNetwork {
 public:
  static constexpr size_t kInputs = 64;

  SmallNetwork(size_t places, size_t questions);

  // The logit of a 1, between -9 and 9. `place` and `question` have to be below
  // those that there are. Inputs should be about as large as 1, and count as
  // 30 at most; those beyond
  // the first kInputs are left out.
  Float Foresee(std::span<const Float> inputs, size_t place, size_t question);
  // What came of the last one that was foreseen. May be left out.
  void Learn(bool bit);

 private:
  static constexpr size_t kHidden = 48;
  // The last 8 are 0 but for the first of them, which is for the offset of an
  // output.
  static constexpr size_t kWidth = kHidden + 8;
  using Row = std::array<Float, kWidth>;
  // Weights, and how large the changes to each were lately, squared.
  struct Weights {
    Row values = {};
    Row squares = {};
  };

  std::vector<Weights> Begin(size_t count, Float size, size_t width);
  static void Change(Weights &weights, const Row &slopes, Float rate);

  uint32_t random_ = 1;
  std::vector<Weights> of_inputs_;
  std::vector<Weights> of_places_;
  std::vector<Weights> of_questions_;
  uint32_t steps_ = 0;

  // What was foreseen last.
  std::array<Float, kInputs> inputs_ = {};
  size_t place_ = 0;
  size_t question_ = 0;
  Row hidden_ = {};
  Float chance_;
};

extern template class SmallNetwork<ExactFloat>;
extern template class SmallNetwork<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_SMALL_NETWORK_H_
