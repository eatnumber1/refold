// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The subchannel data of a sector as its difference from what was predicted,
// and back (refold/subchannel_sector.h).
//
// Claim: every sector comes back from what SplitSubchannelSector makes of it,
// in a file of any number of them.
//
// By induction over the sectors. The invariant is that the predictor that
// splits and the one that rebuilds are in the same state. It holds at the
// start, where both are new. Proved: from any state, a step on any sector gives
// the sector back and leaves the two in the same state.
//
// Taken for granted: KindOf gives one of the three kinds. What a predictor says
// depends on nothing but its state and the kind, and its next state on nothing
// but that and the sector. Which
// functions they are does not matter (any_subchannel_predictor.cc), so a
// mistake in them costs space and never data.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "refold/core/proof/harness.h"
#include "refold/subchannel_predictor.h"
#include "refold/subchannel_sector.h"

namespace refold {
namespace {

// Each byte is a value of its own, so that crux sees that a copy is the same.
SubchannelSector AnySector() {
  SubchannelSector sector;
  for (uint8_t &byte : sector) byte = AnyByte();
  return sector;
}

bool Same(const SubchannelSector &a, const SubchannelSector &b) {
  uint8_t differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
  for (size_t i = 0; i < a.size(); ++i) differs |= a[i] ^ b[i];
  return differs == 0;
}

// Two states that differ predict what differs, for some function.
bool Invariant(const SubchannelPredictor &splits,
               const SubchannelPredictor &rebuilds) {
  return Same(splits.Predict(SubchannelKind::kPlace),
              rebuilds.Predict(SubchannelKind::kPlace));
}

void Prove() {
  // Any state: what a new predictor makes of a sector.
  SubchannelPredictor splits;
  splits.Update(AnySector());
  SubchannelPredictor rebuilds = splits;

  SubchannelSector sector = AnySector();
  SplitSubchannel split = SplitSubchannelSector(splits, sector);
  std::optional<SubchannelSector> rebuilt =
      RebuildSubchannelSector(rebuilds, split.kind, split.difference);
  Check(rebuilt.has_value(), "rebuilds");
  if (!rebuilt.has_value()) return;
  Check(Same(*rebuilt, sector), "same");
  Check(Invariant(splits, rebuilds), "step");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
