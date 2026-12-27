// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/exact_float.h"

#include <bit>
#include <cstdint>

extern "C" {
#include "softfloat.h"
}

namespace refold {
namespace {

float32_t Of(SoftFloat value) { return {value.bits()}; }
SoftFloat From(float32_t value) { return SoftFloat::FromBits(value.v); }

}  // namespace

SoftFloat operator+(SoftFloat one, SoftFloat other) {
  return From(f32_add(Of(one), Of(other)));
}

SoftFloat operator-(SoftFloat one, SoftFloat other) {
  return From(f32_sub(Of(one), Of(other)));
}

SoftFloat operator*(SoftFloat one, SoftFloat other) {
  return From(f32_mul(Of(one), Of(other)));
}

SoftFloat operator/(SoftFloat one, SoftFloat other) {
  return From(f32_div(Of(one), Of(other)));
}

bool operator<(SoftFloat one, SoftFloat other) {
  return f32_lt_quiet(Of(one), Of(other));
}

SoftFloat SquareRoot(SoftFloat value) { return From(f32_sqrt(Of(value))); }

bool HasExactFloats() {
  // The compiler must not know them, or it would do the sums itself.
  volatile float one = 1;
  volatile float little = 0x1p-24F;
  volatile float smallest = 0x1p-126F;
  volatile float subnormal = 0x1p-149F;
  // Half a step more than 1 is 1, and half a step more than the next is the one
  // after that. The first is so also towards 0 and down, and the second up.
  volatile float next = 0x1.000002p0F;
  volatile float same = one + little;
  volatile float more = next + little;
  volatile float made = smallest * 0.5F;
  volatile float taken = subnormal * 0x1p30F;
  // The square of 1 + 2^-12 has a last bit that is rounded away. If the
  // subtraction is fused with it, the bit is left.
  volatile float root = 0x1.001p0F;
  volatile float square = 0x1.002p0F;
  ExactFloat left = ExactFloat(root) * ExactFloat(root) - ExactFloat(square);
  auto is = [](float value, float right) {
    return std::bit_cast<uint32_t>(value) == std::bit_cast<uint32_t>(right);
  };
  return is(same, 1) && is(more, 0x1.000004p0F) && is(made, 0x1p-127F) &&
         is(taken, 0x1p-119F) && left.bits() == 0;
}

}  // namespace refold
