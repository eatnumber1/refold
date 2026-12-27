// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// In place of refold/cd_codes.cc in a proof: functions of which it is known
// only that they give the same for the same input.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/cd_codes.h"
#include "refold/cd_sector.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

// Any function from up to kLargest bytes to kOutput bytes that is called no
// more than twice.
template <size_t kLargest, size_t kOutput>
class AnyFunction {
 public:
  std::array<uint8_t, kOutput> operator()(std::span<const uint8_t> input) {
    std::array<uint8_t, kOutput> output;
    for (uint8_t &byte : output) byte = AnyByte();
    Check(calls_ < 2 && input.size() <= kLargest, "calls");
    if (calls_++ == 0) {
      size_ = input.size();
#pragma clang loop vectorize(disable) interleave(disable)
      for (size_t i = 0; i < size_; ++i) input_[i] = input[i];
      output_ = output;
      return output;
    }
    if (size_ != input.size()) return output;
    // Without a branch for each byte, which would be a path for each. The loops
    // are not vectorized: that would first ask how far the two are apart, which
    // is undefined for pointers into different objects, and crux says so.
    uint8_t differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
    for (size_t i = 0; i < size_; ++i) differs |= input_[i] ^ input[i];
    return differs == 0 ? output_ : output;
  }

 private:
  int calls_ = 0;
  size_t size_ = 0;
  std::array<uint8_t, kLargest> input_{};
  std::array<uint8_t, kOutput> output_{};
};

AnyFunction<kCdSectorBytes, 4> any_edc;
AnyFunction<kCdEccInput, kCdEccBytes> any_ecc;

}  // namespace

uint32_t CdEdc(std::span<const uint8_t> data) {
  std::array<uint8_t, 4> edc = any_edc(data);
  return static_cast<uint32_t>(edc[0]) | static_cast<uint32_t>(edc[1]) << 8 |
         static_cast<uint32_t>(edc[2]) << 16 |
         static_cast<uint32_t>(edc[3]) << 24;
}

std::array<uint8_t, kCdEccBytes> CdEcc(
    std::span<const uint8_t, kCdEccInput> from_header) {
  return any_ecc(from_header);
}

}  // namespace refold
