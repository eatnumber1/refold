// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/gate.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

Comparison OriginalFailed(absl::Status status) {
  return {.same = std::nullopt,
          .original = std::move(status),
          .rebuilt = absl::OkStatus()};
}
Comparison RebuiltFailed(absl::Status status) {
  return {.same = std::nullopt,
          .original = absl::OkStatus(),
          .rebuilt = std::move(status)};
}

}  // namespace

void GateState::Step(uint8_t original, uint8_t rebuilt) {
  same &= original == rebuilt;
  ++compared;
}

bool GateState::Same(uint64_t original_size, uint64_t rebuilt_size) const {
  return same && original_size == rebuilt_size && compared == original_size;
}

Comparison Compare(const Bytes &original, const Bytes &rebuilt,
                   std::span<uint8_t> room) {
  size_t half = room.size() / 2;
  if (half == 0) {
    return OriginalFailed(
        absl::InvalidArgumentError("There is no room to compare in"));
  }
  uint64_t original_size = original.size();
  uint64_t rebuilt_size = rebuilt.size();

  GateState state;
  while (state.same && state.compared < std::min(original_size, rebuilt_size)) {
    size_t count = static_cast<size_t>(std::min<uint64_t>(
        half, std::min(original_size, rebuilt_size) - state.compared));
    std::span<uint8_t> expected = room.first(count);
    std::span<uint8_t> found = room.subspan(half, count);
    absl::Status read = original.ReadAt(state.compared, expected);
    if (!read.ok()) return OriginalFailed(std::move(read));
    // A byte that the read leaves out, though it says OK, must not pass for
    // what the buffer held before.
    for (size_t i = 0; i < count; ++i) {
      found[i] = static_cast<uint8_t>(~expected[i]);
    }
    read = rebuilt.ReadAt(state.compared, found);
    if (!read.ok()) return RebuiltFailed(std::move(read));
    for (size_t i = 0; i < count; ++i) state.Step(expected[i], found[i]);
  }

  if (!state.Same(original_size, rebuilt_size)) {
    return RebuiltFailed(absl::DataLossError(
        absl::StrCat("The rebuilt object of ", rebuilt_size,
                     " bytes is not the original of ", original_size,
                     ": they were compared up to offset ", state.compared)));
  }
  return {.same = SameBytes(original_size),
          .original = absl::OkStatus(),
          .rebuilt = absl::OkStatus()};
}

}  // namespace refold
