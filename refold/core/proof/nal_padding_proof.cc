// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The zeros behind a unit (refold/nal_padding.h).
//
// Claim, for each unit of up to 6 bytes: what stays is the beginning of the
// unit, all that is gone is zeros, and what stays ends with none, unless it is
// one byte. A longer unit goes through the same loop more often: each turn
// takes one zero off the end.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/nal_padding.h"
#endif
#include PROVED_HEADER

int main() {
  constexpr size_t kMost = 6;
  std::array<uint8_t, kMost> bytes;
  for (uint8_t &byte : bytes) byte = refold::AnyByte();
  for (size_t size = 0; size <= kMost; ++size) {
    // Each size is a run of its own.
    if (size < kMost && !refold::AnyBool()) continue;
    std::span<const uint8_t> unit = std::span(bytes).first(size);
    std::span<const uint8_t> rest = refold::WithoutPadding(unit);
    refold::Check(rest.data() == bytes.data() && rest.size() <= size, "begin");
    refold::Check(rest.empty() == unit.empty(), "first");
    for (size_t i = rest.size(); i < size; ++i) {
      refold::Check(bytes[i] == 0, "zeros");
    }
    if (rest.size() > 1) refold::Check(rest.back() != 0, "all");
    refold::Reached();
    return 0;
  }
  return 0;
}
