// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The chances that GeneralModel learns (LearnedChance of
// refold/general_step.h): whatever the numbers are, a chance moves towards its
// bit and never past it, and its count does not touch it. See
// general_seen_proof.cc.
#include <bit>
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

void ProveLearned() {
  auto before =
      std::bit_cast<LearnedChance>(static_cast<uint32_t>(AnyNumber()));
  bool bit = AnyBool();
  auto most = static_cast<uint32_t>(AnyNumber());
  Assume(most <= 1023 && before.count() <= most);
  ForEachRate([&](uint16_t rate) {
    LearnedChance learned = before;
    learned.Learn(bit, rate, most);
    Check(bit ? learned.chance() >= before.chance()
              : learned.chance() <= before.chance(),
          "learned-not-past");
  });
  LearnedChance learned = before;
  learned.Learn(bit, kGeneralTables.rates[0], most);
  Check(learned.count() >= before.count() && learned.count() <= most,
        "learned-count");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveLearned();
  refold::Reached();
  return 0;
}
