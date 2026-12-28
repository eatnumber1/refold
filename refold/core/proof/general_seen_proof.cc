// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What GeneralModel has seen of a bit (SeenBits of refold/general_step.h).
//
// Whoever reads computes what the writer did, by the same code from the same
// numbers. That fails only if a result is not defined, or if a number leaves
// the range that the next step takes for granted. Here it is proved, whatever
// the numbers are, that nothing overflows, that a chance moves towards its bit
// and never past it, that the count and the last bits stay what they are, and
// that each has a kind.
//
// The other parts have proofs of their own, because the solver takes too long
// over a check that comes after the products of another part.
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/general_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// Calls `prove` with each rate that a chance may learn at. The solver takes too
// long over all of them at once.
template <typename Prove>
void ForEachRate(const Prove &prove) {
  uint16_t before = 0;
  for (uint16_t rate : kGeneralTables.rates) {
    if (rate != before) prove(rate);
    before = rate;
  }
}

void ProveSeen() {
  SeenBits before = {.chance = static_cast<uint16_t>(AnyNumber()),
                     .count = AnyByte(),
                     .last = AnyByte()};
  Assume(before.last != 0);
  bool bit = AnyBool();
  ForEachRate([&](uint16_t rate) {
    SeenBits seen = before;
    seen.Learn(bit, rate);
    Check(bit ? seen.chance >= before.chance : seen.chance <= before.chance,
          "seen-not-past");
  });
  SeenBits seen = before;
  seen.Learn(bit, kGeneralTables.rates[0]);
  Check(seen.count != 0 && seen.count >= before.count, "seen-count");
  Check(seen.last != 0 && (seen.last & 1) == (bit ? 1 : 0), "seen-last");

  auto logit = static_cast<int32_t>(static_cast<int16_t>(AnyNumber()));
  Assume(logit >= -kMostLogit && logit <= kMostLogit);
  Check(KindOfSeen(seen, logit) < kSeenKinds, "kind");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveSeen();
  refold::Reached();
  return 0;
}
