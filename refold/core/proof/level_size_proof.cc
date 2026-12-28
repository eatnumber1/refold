// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The sizes of coefficients (LevelSize in refold/level_size.h).
//
// Claim: each size from 1 to kMostSize has a step of kMostStep at most and a
// rest of LevelSizeBits() bits, and is given back from them. And whatever step
// and rest a damaged file has, they give a size in that range, which is split
// into just these: no two forms are the same size.
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/level_size.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

bool IsWhole(LevelSize size) {
  return size.step <= LevelSize::kMostStep &&
         size.rest >> LevelSizeBits(size.step) == 0;
}

void ProveSize() {
  auto size = static_cast<uint32_t>(AnyNumber());
  Assume(size >= 1 && size <= LevelSize::kMostSize);
  LevelSize split = LevelSizeOf(size);
  Check(IsWhole(split), "split");
  Check(LevelOf(split) == size, "size");
  if (split.step == LevelSize::kMostStep) ReachedPart("largest");
}

void ProveSplit() {
  LevelSize split = {.step = static_cast<uint32_t>(AnyNumber()),
                     .rest = static_cast<uint32_t>(AnyNumber())};
  Assume(split.step <= LevelSize::kMostStep);
  Assume(IsWhole(split));
  uint32_t size = LevelOf(split);
  Check(size >= 1 && size <= LevelSize::kMostSize, "range");
  LevelSize again = LevelSizeOf(size);
  Check(again.step == split.step && again.rest == split.rest, "again");
  if (split.step < LevelSize::kExact) ReachedPart("exact");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveSize();
  refold::ProveSplit();
  refold::Reached();
  return 0;
}
