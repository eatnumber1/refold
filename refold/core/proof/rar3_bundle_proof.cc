// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The step of RAR's filter for Itanium (MoveRar3Bundle in
// refold/rar3_filter_steps.h).
//
// Claim: any bundle comes back, both ways. A step takes nothing from the
// bundles before it but how many there are.
#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/rar3_filter_steps.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

void Prove() {
  std::array<uint8_t, kRar3Bundle> bytes;
  for (uint8_t &byte : bytes) byte = AnyByte();
  auto number = static_cast<uint32_t>(AnyNumber());
  bool first = AnyBool();
  std::array<uint8_t, kRar3Bundle> moved = bytes;
  MoveRar3Bundle(moved, number, first);
  MoveRar3Bundle(moved, number, !first);
  uint8_t differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
  for (size_t i = 0; i < kRar3Bundle; ++i) differs |= bytes[i] ^ moved[i];
  Check(differs == 0, "bundle");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
