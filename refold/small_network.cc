// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/small_network.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/exact_float.h"

namespace refold {
namespace {

// Beyond this nothing more changes with the number of steps, which FromWhole()
// could not take.
constexpr uint32_t kMostSteps = 4'000'000;

template <class Float>
Float Size(Float value) {
  return value < Float(0.0F) ? Float(0.0F) - value : value;
}

}  // namespace

template <class Float>
SmallNetwork<Float>::SmallNetwork(size_t places, size_t questions)
    : of_inputs_(Begin(kInputs, Float(0.15F), kHidden)),
      of_places_(Begin(places, Float(0.15F), kHidden)),
      of_questions_(Begin(questions, Float(0.045F), kHidden + 1)) {}

// Weights of up to `size`, by chance, as equal ones would stay equal.
template <class Float>
std::vector<typename SmallNetwork<Float>::Weights> SmallNetwork<Float>::Begin(
    size_t count, Float size, size_t width) {
  std::vector<Weights> all(count);
  for (Weights &weights : all) {
    for (size_t i = 0; i < width; ++i) {
      random_ = random_ * 1'664'525 + 1'013'904'223;
      auto number = static_cast<int32_t>(random_ >> 9) - (1 << 22);
      weights.values[i] =
          FromWhole<Float>(number) * PowerOfTwo<Float>(-22) * size;
    }
    weights.squares.fill(Float(0.001F));
  }
  return all;
}

template <class Float>
Float SmallNetwork<Float>::Foresee(std::span<const Float> inputs, size_t place,
                                   size_t question) {
  inputs_ = {};
  for (size_t i = 0; i < std::min(inputs.size(), kInputs); ++i) {
    // One that is not finite would stay in the weights for good.
    inputs_[i] = Clamped(inputs[i], Float(-30.0F), Float(30.0F));
  }
  place_ = place;
  question_ = question;
  hidden_ = of_places_[place].values;
  for (size_t i = 0; i < kInputs; ++i) {
    for (size_t j = 0; j < kWidth; ++j) {
      hidden_[j] = hidden_[j] + inputs_[i] * of_inputs_[i].values[j];
    }
  }
  Float one(1.0F);
  for (Float &value : hidden_) value = value / (one + Size(value));
  hidden_[kHidden] = one;

  // In lanes, as in DeepCoder.
  constexpr size_t kLanes = 8;
  static_assert(kWidth % kLanes == 0);
  const Row &weights = of_questions_[question].values;
  std::array<Float, kLanes> sums;
  for (size_t i = 0; i < kWidth; i += kLanes) {
    for (size_t lane = 0; lane < kLanes; ++lane) {
      sums[lane] = sums[lane] + hidden_[i + lane] * weights[i + lane];
    }
  }
  Float logit = ((sums[0] + sums[4]) + (sums[2] + sums[6])) +
                ((sums[1] + sums[5]) + (sums[3] + sums[7]));
  logit = Clamped(logit, Float(-9.0F), Float(9.0F));
  chance_ = Sigmoid(logit);
  return logit;
}

// Each weight by its slope, over how large its slopes were lately (RMSProp).
template <class Float>
void SmallNetwork<Float>::Change(Weights &weights, const Row &slopes,
                                 Float rate) {
  for (size_t i = 0; i < kWidth; ++i) {
    Float &square = weights.squares[i];
    square = square + Float(0.001F) * (slopes[i] * slopes[i] - square);
    weights.values[i] = weights.values[i] +
                        rate * slopes[i] / SquareRoot(square + Float(1e-6F));
  }
}

template <class Float>
void SmallNetwork<Float>::Learn(bool bit) {
  Float one(1.0F);
  // Fast at first.
  steps_ = std::min(steps_ + 1, kMostSteps);
  Float steps = FromWhole<Float>(static_cast<int32_t>(steps_));
  Float rate = Float(0.0008F) *
               (one + Float(8.0F) / (one + steps * Float(1.0F / 20'000)));

  Float miss = Float(bit ? 1.0F : 0.0F) - chance_;
  Weights &question = of_questions_[question_];
  Row of_output = {};
  Row of_hidden = {};
  for (size_t i = 0; i < kWidth; ++i) of_output[i] = miss * hidden_[i];
  for (size_t i = 0; i < kHidden; ++i) {
    // The slope of x / (1 + |x|).
    Float rest = one - Size(hidden_[i]);
    of_hidden[i] = miss * question.values[i] * rest * rest;
  }
  Change(question, of_output, rate);
  Change(of_places_[place_], of_hidden, rate);
  for (size_t i = 0; i < kInputs; ++i) {
    // Most are 0, and would change nothing but the squares.
    if (inputs_[i].bits() << 1 == 0) continue;
    Row slopes;
    for (size_t j = 0; j < kWidth; ++j) slopes[j] = inputs_[i] * of_hidden[j];
    Change(of_inputs_[i], slopes, rate);
  }
}

template class SmallNetwork<ExactFloat>;
template class SmallNetwork<SoftFloat>;

}  // namespace refold
