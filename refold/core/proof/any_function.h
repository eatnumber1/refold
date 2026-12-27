// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Any function, for the stand-ins of a proof.
#ifndef REFOLD_CORE_PROOF_ANY_FUNCTION_H_
#define REFOLD_CORE_PROOF_ANY_FUNCTION_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/core/proof/harness.h"

namespace refold {

// Any function from up to kLargest bytes to kOutput bytes that is called no
// more than kMost times: it gives any bytes, but the same for the same input.
template <size_t kLargest, size_t kOutput, size_t kMost>
class AnyFunction {
 public:
  std::array<uint8_t, kOutput> operator()(std::span<const uint8_t> input) {
    Check(calls_ < kMost && input.size() <= kLargest, "calls");
    for (size_t i = 0; i < calls_; ++i) {
      if (memory_[i].Has(input)) return memory_[i].output;
    }
    Call &call = memory_[calls_++];
    call.size = input.size();
#pragma clang loop vectorize(disable) interleave(disable)
    for (size_t i = 0; i < call.size; ++i) call.input[i] = input[i];
    for (uint8_t &byte : call.output) byte = AnyByte();
    return call.output;
  }

 private:
  struct Call {
    // Without a branch for each byte, which would be a path for each. The loops
    // are not vectorized: that would first ask how far the two are apart, which
    // is undefined for pointers into different objects, and crux says so.
    bool Has(std::span<const uint8_t> other) const {
      if (size != other.size()) return false;
      uint8_t differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
      for (size_t i = 0; i < size; ++i) differs |= input[i] ^ other[i];
      return differs == 0;
    }

    size_t size = 0;
    std::array<uint8_t, kLargest> input = {};
    std::array<uint8_t, kOutput> output = {};
  };

  size_t calls_ = 0;
  std::array<Call, kMost> memory_ = {};
};

}  // namespace refold

#endif  // REFOLD_CORE_PROOF_ANY_FUNCTION_H_
