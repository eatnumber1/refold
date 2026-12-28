// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Numbers with a floating point, of 32 bits and of 64, for models that stored
// data depends on: the same operations in the same order give the same bits on
// every machine (DESIGN.md, section 6.8).
//
// There are two kinds. ExactFloat and ExactDouble use the processor, and
// SoftFloat and SoftDouble only integers, so that nothing about the processor
// or the compiler can change it. A model is a template over the kind. SoftFloat
// is the reference: tests compare the two, and it can read what a machine with
// other floating point cannot.
//
// Only what is here may be used: +, -, *, / and SquareRoot, of which IEEE 754
// says every bit, and what is made of them. There is no fused operation, as
// not every processor has it. The compiler must not fuse two operations either:
// .bazelrc says so (-ffp-contract=off), and HasExactFloats() sees if it did.
// The functions of the math library are never used: they differ.
//
// Stored data depends on all of this.
#ifndef REFOLD_EXACT_FLOAT_H_
#define REFOLD_EXACT_FLOAT_H_

#include <bit>
#include <cfloat>
#include <cstdint>
#include <limits>

#if defined(__FAST_MATH__) || FLT_EVAL_METHOD != 0
#error "This needs floating point that is done as it is written."
#endif

namespace refold {

class ExactFloat {
 public:
  constexpr ExactFloat() = default;
  // A number that is written in the code. It is rounded by the compiler, to the
  // nearest.
  constexpr explicit ExactFloat(float value) : value_(value) {}

  static constexpr ExactFloat FromBits(uint32_t bits) {
    return ExactFloat(std::bit_cast<float>(bits));
  }
  constexpr uint32_t bits() const { return std::bit_cast<uint32_t>(value_); }

  friend constexpr ExactFloat operator+(ExactFloat one, ExactFloat other) {
    return ExactFloat(one.value_ + other.value_);
  }
  friend constexpr ExactFloat operator-(ExactFloat one, ExactFloat other) {
    return ExactFloat(one.value_ - other.value_);
  }
  friend constexpr ExactFloat operator*(ExactFloat one, ExactFloat other) {
    return ExactFloat(one.value_ * other.value_);
  }
  friend constexpr ExactFloat operator/(ExactFloat one, ExactFloat other) {
    return ExactFloat(one.value_ / other.value_);
  }
  friend constexpr bool operator<(ExactFloat one, ExactFloat other) {
    return one.value_ < other.value_;
  }
  friend ExactFloat SquareRoot(ExactFloat value) {
    return ExactFloat(__builtin_sqrtf(value.value_));
  }

 private:
  static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);
  float value_ = 0;
};

class SoftFloat {
 public:
  constexpr SoftFloat() = default;
  constexpr explicit SoftFloat(float value)
      : bits_(std::bit_cast<uint32_t>(value)) {}

  static constexpr SoftFloat FromBits(uint32_t bits) {
    SoftFloat result;
    result.bits_ = bits;
    return result;
  }
  constexpr uint32_t bits() const { return bits_; }

  friend SoftFloat operator+(SoftFloat one, SoftFloat other);
  friend SoftFloat operator-(SoftFloat one, SoftFloat other);
  friend SoftFloat operator*(SoftFloat one, SoftFloat other);
  friend SoftFloat operator/(SoftFloat one, SoftFloat other);
  friend bool operator<(SoftFloat one, SoftFloat other);
  friend SoftFloat SquareRoot(SoftFloat value);

 private:
  uint32_t bits_ = 0;
};

// The same of 64 bits, for sums that lose too much in 32. The functions below
// are for those of 32.
class ExactDouble {
 public:
  constexpr ExactDouble() = default;
  constexpr explicit ExactDouble(double value) : value_(value) {}
  constexpr explicit ExactDouble(ExactFloat value)
      : value_(static_cast<double>(std::bit_cast<float>(value.bits()))) {}

  static constexpr ExactDouble FromBits(uint64_t bits) {
    return ExactDouble(std::bit_cast<double>(bits));
  }
  constexpr uint64_t bits() const { return std::bit_cast<uint64_t>(value_); }
  // The nearest of 32 bits.
  constexpr ExactFloat Narrow() const {
    return ExactFloat(static_cast<float>(value_));
  }

  friend constexpr ExactDouble operator+(ExactDouble one, ExactDouble other) {
    return ExactDouble(one.value_ + other.value_);
  }
  friend constexpr ExactDouble operator-(ExactDouble one, ExactDouble other) {
    return ExactDouble(one.value_ - other.value_);
  }
  friend constexpr ExactDouble operator*(ExactDouble one, ExactDouble other) {
    return ExactDouble(one.value_ * other.value_);
  }
  friend constexpr ExactDouble operator/(ExactDouble one, ExactDouble other) {
    return ExactDouble(one.value_ / other.value_);
  }
  friend constexpr bool operator<(ExactDouble one, ExactDouble other) {
    return one.value_ < other.value_;
  }
  friend ExactDouble SquareRoot(ExactDouble value) {
    return ExactDouble(__builtin_sqrt(value.value_));
  }

 private:
  static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);
  double value_ = 0;
};

class SoftDouble {
 public:
  constexpr SoftDouble() = default;
  constexpr explicit SoftDouble(double value)
      : bits_(std::bit_cast<uint64_t>(value)) {}
  explicit SoftDouble(SoftFloat value);

  static constexpr SoftDouble FromBits(uint64_t bits) {
    SoftDouble result;
    result.bits_ = bits;
    return result;
  }
  constexpr uint64_t bits() const { return bits_; }
  SoftFloat Narrow() const;

  friend SoftDouble operator+(SoftDouble one, SoftDouble other);
  friend SoftDouble operator-(SoftDouble one, SoftDouble other);
  friend SoftDouble operator*(SoftDouble one, SoftDouble other);
  friend SoftDouble operator/(SoftDouble one, SoftDouble other);
  friend bool operator<(SoftDouble one, SoftDouble other);
  friend SoftDouble SquareRoot(SoftDouble value);

 private:
  uint64_t bits_ = 0;
};

// Whether this thread's floating point does what ExactFloat and ExactDouble
// need. Something else in the process may have told the processor to round in
// another way, or to take the smallest numbers for 0, which is faster. Or the
// compiler was told to fuse operations. Ask before a model is used, on each
// thread that uses it.
bool HasExactFloats();

// `value` if it is between the two, or the nearer one. Of what is no number it
// makes `least`.
template <class Float>
constexpr Float Clamped(Float value, Float least, Float most) {
  if (!(least < value)) return least;
  return most < value ? most : value;
}

// The whole number that is nearest to `value`, the even one of two. `value` has
// to be between -2^22 and 2^22.
template <class Float>
constexpr int32_t Nearest(Float value) {
  // From here up to its double, the numbers are 1 apart.
  constexpr Float kOnes(0x1.8p23F);
  return static_cast<int32_t>((value + kOnes).bits() - kOnes.bits());
}

// `value`, which has to be between -2^22 and 2^22.
template <class Float>
constexpr Float FromWhole(int32_t value) {
  constexpr Float kOnes(0x1.8p23F);
  return Float::FromBits(kOnes.bits() + static_cast<uint32_t>(value)) - kOnes;
}

// 2^power, of -126 to 127.
template <class Float>
constexpr Float PowerOfTwo(int32_t power) {
  return Float::FromBits(static_cast<uint32_t>(power + 127) << 23);
}

// e^value, within 2 units of the last place. Beyond -87 and 88 it is that of
// those, and of what is no number that of -87.
template <class Float>
constexpr Float Exponential(Float value) {
  value = Clamped(value, Float(-87.0F), Float(88.0F));
  int32_t power = Nearest(value * Float(0x1.715476p+0F));
  Float whole = FromWhole<Float>(power);
  // The logarithm of 2 in two parts. The first has so few bits that its
  // product is exact.
  Float rest = value - whole * Float(0x1.62e4p-1F);
  rest = rest - whole * Float(0x1.7f7d1cp-20F);
  // The series of e^rest, up to rest^7 / 5040.
  Float sum(1.0F / 5040);
  sum = sum * rest + Float(1.0F / 720);
  sum = sum * rest + Float(1.0F / 120);
  sum = sum * rest + Float(1.0F / 24);
  sum = sum * rest + Float(1.0F / 6);
  sum = sum * rest + Float(0.5F);
  sum = sum * rest + Float(1.0F);
  sum = sum * rest + Float(1.0F);
  return sum * PowerOfTwo<Float>(power);
}

// The natural logarithm, within 2 units of the last place, or within 2^-23 near
// 1. Below 2^-126 it is that of 2^-126, also of what is no number, and beyond
// the largest finite number that of the latter.
template <class Float>
constexpr Float Logarithm(Float value) {
  // Also so that the bits of what is no number do not matter, which differ
  // between processors.
  value = Clamped(value, Float(0x1p-126F), Float(0x1.fffffep127F));
  // It is 2^power times a number between about 0.71 and 1.41.
  constexpr uint32_t kLeast = 0x3f35'04f3;
  uint32_t above = value.bits() - kLeast;
  int32_t power = static_cast<int32_t>(above) >> 23;
  Float part = Float::FromBits((above & 0x7f'ffffU) + kLeast);
  Float one(1.0F);
  // The logarithm of (1 + ratio) / (1 - ratio) is
  // 2 * (ratio + ratio^3 / 3 + ratio^5 / 5 and so on).
  Float ratio = (part - one) / (part + one);
  Float square = ratio * ratio;
  Float sum(2.0F / 9);
  sum = sum * square + Float(2.0F / 7);
  sum = sum * square + Float(2.0F / 5);
  sum = sum * square + Float(2.0F / 3);
  sum = sum * square * ratio;
  Float whole = FromWhole<Float>(power);
  // From the smallest to the largest.
  sum = sum + whole * Float(0x1.7f7d1cp-20F);
  sum = sum + Float(2.0F) * ratio;
  return sum + whole * Float(0x1.62e4p-1F);
}

// 1 / (1 + e^-value): the chance of which `value` is the logit.
template <class Float>
constexpr Float Sigmoid(Float value) {
  Float one(1.0F);
  return one / (one + Exponential(Float(0.0F) - value));
}

}  // namespace refold

#endif  // REFOLD_EXACT_FLOAT_H_
