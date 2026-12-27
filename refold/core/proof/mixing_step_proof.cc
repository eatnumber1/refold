// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of MixingCoder (refold/mixing_step.h).
//
// Whoever reads computes what the writer did, by the same code from the same
// numbers. That fails only if a result is not defined. Here it is proved for
// the counters, whatever they are: nothing overflows, a chance moves towards
// its bit and never past it, and a counter keeps what it is given without its
// fields touching each other.
//
// The opinions and weights multiply two unknown numbers, which takes the solver
// too long. They are few enough to try them all: see MixingStepTest.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/mixing_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

uint16_t Any16() { return static_cast<uint16_t>(AnyNumber()); }

void ProveCounter() {
  uint16_t slow = Any16();
  uint16_t fast = Any16();
  auto count = static_cast<uint32_t>(AnyNumber());
  MixingCounter counter(slow, fast, count);
  Check(counter.slow() == (slow & 0xFFFC), "counter-slow");
  Check(counter.fast() == (fast & 0xFFC0), "counter-fast");
  Check(counter.count() == (count < 255 ? count : 255), "counter-count");
  MixingCounter first;
  Check(first.slow() == 1U << 15 && first.fast() == 1U << 15 &&
            first.count() == 0,
        "counter-first");
}

void ProveChances() {
  MixingLanes<uint16_t> chances;
  MixingLanes<uint16_t> rates;
  // The lanes are alike, so one of them stands for all.
  uint16_t before = Any16();
  chances.at[0] = before;
  rates.at[0] = Any16();
  bool bit = AnyBool();
  LearnChances(bit, rates, chances);
  uint16_t after = chances.at[0];
  Check(bit ? after >= before : after <= before, "not-past");
}

}  // namespace
}  // namespace refold

int main() {
  // First, because the solver takes too long over its product if a check of the
  // counters has failed before, as with the bugs that are planted there.
  refold::ProveChances();
  refold::ProveCounter();
  refold::Reached();
  return 0;
}
