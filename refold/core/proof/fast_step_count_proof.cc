// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a SingleCell learns (refold/fast_step.h): for every cell, bit and rate
// nothing overflows, and the count goes up by one until it is full, whatever
// the chance does.
//
// fast_step_one_proof.cc and fast_step_zero_proof.cc have its chance. In one
// proof the solver found no end in a minute; apart they take seconds.
#include <algorithm>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/fast_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

SingleCell AnyCell() {
  return SingleCell(static_cast<uint32_t>(AnyNumber()));
}

uint16_t AnyRate() { return static_cast<uint16_t>(AnyNumber()); }

void ProveCount() {
  SingleCell before = AnyCell();
  SingleCell after = before;
  after.Learn(AnyBool(), AnyRate());
  Check(after.count() == std::min(before.count() + 1, SingleCell::kMostCount),
        "count");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveCount();
  refold::Reached();
  return 0;
}
