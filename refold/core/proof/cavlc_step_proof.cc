// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The codes of H.264's CAVLC that are calculated (refold/h264_cavlc_step.h).
//
// Claim: whatever bits a number is read from, it is written as just these. So a
// slice that was read is written again as it was (ReadH264Slice in
// refold/h264_slice_data.h). The codes that are in tables have the same claim,
// and the compiler checks it for all of them (AreRight in refold/h264_cavlc.h).
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/h264_cavlc_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// Any bits that begin with so many zeros and a 1.
uint64_t AnyAfter(uint32_t zeros) {
  return (AnyNumber() | uint64_t{1} << 63) >> zeros;
}

bool IsSame(uint64_t window, CavlcRead read, CavlcCode code) {
  return code.length == read.length &&
         code.bits == window >> (64 - read.length);
}

void ProveNumber(uint32_t zeros) {
  uint64_t window = AnyAfter(zeros);
  CavlcRead read = CavlcNumberAfter(window, zeros);
  Check(read.length <= kCavlcMostBits, "number_length");
  Check(read.value <= kCavlcMostNumber, "number_range");
  Check(CavlcNumberZeros(read.value) == zeros, "number_zeros");
  CavlcCode code = {.bits = uint64_t{read.value} + 1, .length = 2 * zeros + 1};
  Check(IsSame(window, read, code), "number");
  if (zeros == kCavlcMostNumberZeros) ReachedPart("longest_number");
}

void ProveLevel(uint32_t zeros, uint32_t order) {
  uint64_t window = AnyAfter(zeros);
  CavlcRead read = CavlcLevelAfter(window, zeros, order);
  Check(read.length <= kCavlcMostBits, "level_length");
  Check(read.value <= CavlcMostLevel(order), "level_range");
  Check(CavlcLevelZeros(read.value, order) == zeros, "level_zeros");
  Check(IsSame(window, read, CavlcLevelWith(read.value, zeros, order)),
        "level");
  if (zeros == kCavlcMostZeros) ReachedPart("longest_level");
}

}  // namespace
}  // namespace refold

int main() {
  // A shift by a number that crux knows is much easier than one by any.
  for (uint32_t zeros = 0; zeros <= refold::kCavlcMostNumberZeros; ++zeros) {
    refold::ProveNumber(zeros);
  }
  for (uint32_t order = 0; order <= refold::kCavlcMostOrder; ++order) {
    for (uint32_t zeros = 0; zeros <= refold::kCavlcMostZeros; ++zeros) {
      refold::ProveLevel(zeros, order);
    }
  }
  refold::Reached();
  return 0;
}
