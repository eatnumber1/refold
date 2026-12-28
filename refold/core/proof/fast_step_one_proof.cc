// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a SingleCell learns from a 1 (refold/fast_step.h): for every cell and
// rate nothing overflows, and the chance goes up by as much as the rate says,
// never past the highest one. See fast_step_count_proof.cc.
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

void ProveOne() {
  SingleCell before = AnyCell();
  SingleCell after = before;
  uint16_t rate = AnyRate();
  after.Learn(true, rate);
  // First without the product, which the solver then sees twice in one form.
  uint32_t left = before.whole_chance() ^ SingleCell::kMostChance;
  Check(left == SingleCell::kMostChance - before.whole_chance(), "left");
  uint32_t far = left / 64 * rate / 1024;
  Check(after.whole_chance() == before.whole_chance() + far, "how-far");
  Check(after.whole_chance() >= before.whole_chance(), "not-past");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveOne();
  refold::Reached();
  return 0;
}
