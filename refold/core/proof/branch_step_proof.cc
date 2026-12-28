// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps that put places for the distances of calls (refold/branch_step.h).
//
// Whatever 5 or 4 bytes a step is given, wherever they are, the step back makes
// the same bytes again, and both go on after as many bytes. A step that goes on
// by all of its bytes shares none with another. One that goes on by 1 has
// changed nothing, and hangs on its first byte alone: the others may be changed
// by later steps before the way back comes to it. So by induction the way back
// goes in the same steps as the way there, and data of any length comes back.
#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/branch_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

template <size_t kSize, class Step>
void ProveBack(Step step) {
  std::array<uint8_t, kSize> code;
  for (uint8_t &byte : code) byte = AnyByte();
  std::array<uint8_t, kSize> before = code;
  auto at = static_cast<uint32_t>(AnyNumber());
  size_t there = step(BranchForm::kPlace, at, code);
  bool is_same = true;
  for (size_t i = 0; i < kSize; ++i) is_same = is_same && code[i] == before[i];
  Check(there == kSize || (there == 1 && is_same), "leaves-nothing");
  if (there == 1) {
    std::array<uint8_t, kSize> later = code;
    for (size_t i = 1; i < kSize; ++i) later[i] = AnyByte();
    Check(step(BranchForm::kDistance, at, later) == 1, "first-byte-alone");
  }
  size_t back = step(BranchForm::kDistance, at, code);
  Check(back == there, "same-way");
  for (size_t i = 0; i < kSize; ++i) Check(code[i] == before[i], "same-bytes");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveBack<5>(refold::StepX86Branch);
  refold::ProveBack<4>(refold::StepPowerPcBranch);
  refold::Reached();
  return 0;
}
