// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Eight numbers that are worked on side by side, for models that stored data
// depends on. What is done to them is what refold/exact_float.h has, so the
// bits are the same on every machine, whether its processor takes eight, four
// or one at a time.
#ifndef REFOLD_EIGHT_FLOATS_H_
#define REFOLD_EIGHT_FLOATS_H_

#include <array>
#include <cstddef>

#include "refold/exact_float.h"

namespace refold {

inline constexpr size_t kEight = 8;

template <class Float>
struct EightFloats {
  std::array<Float, kEight> lanes = {};

  static constexpr EightFloats All(Float value) {
    EightFloats result;
    result.lanes.fill(value);
    return result;
  }

  constexpr Float &operator[](size_t i) { return lanes[i]; }
  constexpr const Float &operator[](size_t i) const { return lanes[i]; }

  // `make` of each lane's number.
  template <class Make>
  static constexpr EightFloats Of(Make make) {
    EightFloats result;
    for (size_t i = 0; i < kEight; ++i) result.lanes[i] = make(i);
    return result;
  }

  friend constexpr EightFloats operator+(const EightFloats &one,
                                         const EightFloats &other) {
    return Of([&](size_t i) { return one.lanes[i] + other.lanes[i]; });
  }
  friend constexpr EightFloats operator-(const EightFloats &one,
                                         const EightFloats &other) {
    return Of([&](size_t i) { return one.lanes[i] - other.lanes[i]; });
  }
  friend constexpr EightFloats operator*(const EightFloats &one,
                                         const EightFloats &other) {
    return Of([&](size_t i) { return one.lanes[i] * other.lanes[i]; });
  }
  friend constexpr EightFloats operator/(const EightFloats &one,
                                         const EightFloats &other) {
    return Of([&](size_t i) { return one.lanes[i] / other.lanes[i]; });
  }
  friend constexpr EightFloats operator+(const EightFloats &one, Float other) {
    return Of([&](size_t i) { return one.lanes[i] + other; });
  }
  friend constexpr EightFloats operator-(const EightFloats &one, Float other) {
    return Of([&](size_t i) { return one.lanes[i] - other; });
  }
  friend constexpr EightFloats operator*(const EightFloats &one, Float other) {
    return Of([&](size_t i) { return one.lanes[i] * other; });
  }

  // The sum of all, in an order that adds four, and then two, at once.
  constexpr Float Sum() const {
    return ((lanes[0] + lanes[4]) + (lanes[2] + lanes[6])) +
           ((lanes[1] + lanes[5]) + (lanes[3] + lanes[7]));
  }
};

template <class Float>
constexpr EightFloats<Float> Clamped(const EightFloats<Float> &values,
                                     Float least, Float most) {
  return EightFloats<Float>::Of(
      [&](size_t i) { return Clamped(values.lanes[i], least, most); });
}

template <class Float>
constexpr EightFloats<Float> Exponential(const EightFloats<Float> &values) {
  return EightFloats<Float>::Of(
      [&](size_t i) { return Exponential(values.lanes[i]); });
}

template <class Float>
constexpr EightFloats<Float> Logarithm(const EightFloats<Float> &values) {
  return EightFloats<Float>::Of(
      [&](size_t i) { return Logarithm(values.lanes[i]); });
}

}  // namespace refold

#endif  // REFOLD_EIGHT_FLOATS_H_
