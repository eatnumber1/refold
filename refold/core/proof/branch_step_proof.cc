// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps that put places for the distances of calls (refold/branch_step.h).
//
// Whatever 5 or 4 bytes a step is given, wherever they are, the step back makes
// the same bytes again, and both go on after as many bytes. So by induction the
// way back meets the same bytes at the same places as the way there left, and
// data of any length comes back. (A step of x86 that goes on by 1 has changed
// nothing, and one that goes on by 5 leaves behind what it changed.)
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
