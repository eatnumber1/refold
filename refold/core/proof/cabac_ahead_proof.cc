// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How many bits H.264's CabacReader has ahead makes no difference to what a
// step does. What it is for is in cabac_step_proof.cc.
//
// By induction over them. Proved: from any number of bits on, one more leaves
// the step as it is, and is left over after it.
#include <cstdint>

#include "refold/core/proof/cabac_invariant.h"
#include "refold/core/proof/harness.h"
#include "refold/h264_cabac.h"

namespace refold {
namespace {

void ProveAhead() {
  uint32_t ahead = AnyUpTo(47);
  Assume(ahead >= kCabacStepBits);
  CabacReaderState shorter = AnyReader(ahead);
  uint64_t bit = AnyBool() ? 1 : 0;
  CabacReaderState reader = {.value = shorter.value * 2 + bit,
                             .range = shorter.range,
                             .ahead = ahead + 1};
  Kind kind = EachKind();
  uint32_t less_likely = AnyPart(reader.range);
  Check(Read(kind, reader, less_likely) == Read(kind, shorter, less_likely),
        "value");
  Check(reader.range == shorter.range, "same range");
  Check(reader.ahead == shorter.ahead + 1, "same ahead");
  Check(reader.value == shorter.value * 2 + bit, "same offset");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveAhead();
  return 0;
}
