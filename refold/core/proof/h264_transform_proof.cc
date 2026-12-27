// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The transforms that make H.264's pictures (refold/h264_transform_step.h).
//
// Whoever reads makes the writer's pictures, by the same code from the same
// numbers. That fails only if a result is not defined. Here it is proved that
// nothing overflows, whatever a stream has: of numbers up to kH264MostScaled
// one direction makes numbers up to eight times that, and the other direction
// up to 64 times, which still leaves room for what is added to them.
#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/h264_transform_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// In one comparison, since crux takes each branch apart.
bool IsUpTo(int32_t value, int32_t most) {
  auto end = static_cast<uint32_t>(most);
  return static_cast<uint32_t>(value) + end <= 2 * end;
}

template <size_t kSize>
std::array<int32_t, kSize> AnyUpTo(int32_t most) {
  std::array<int32_t, kSize> values;
  for (int32_t &value : values) {
    value = static_cast<int32_t>(AnyNumber());
    Assume(IsUpTo(value, most));
  }
  return values;
}

template <size_t kSize>
bool AreUpTo(const std::array<int32_t, kSize> &values, int32_t most) {
  bool are = true;
  for (int32_t value : values) are &= IsUpTo(value, most);
  return are;
}

void Prove(int32_t most) {
  Check(AreUpTo(H264Hadamard4(AnyUpTo<4>(most)), 4 * most), "hadamard");
  Check(AreUpTo(H264Transform4(AnyUpTo<4>(most)), 4 * most), "four");
  // The two halves of the last one apart, as the solver takes too long over
  // both together.
  int32_t even = most / 2 * 7;
  int32_t odd = most / 8 * 35;
  Check(AreUpTo(H264EvenHalf8(AnyUpTo<4>(most)), even), "even");
  Check(AreUpTo(H264OddHalf8(AnyUpTo<4>(most)), odd), "odd");
  Check(AreUpTo(H264JoinHalves8(AnyUpTo<4>(even), AnyUpTo<4>(odd)), 8 * most),
        "eight");
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove(refold::kH264MostScaled);
  refold::Prove(8 * refold::kH264MostScaled);
  refold::Reached();
  return 0;
}
