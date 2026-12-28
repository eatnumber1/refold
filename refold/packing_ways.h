// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Ways to pack a block of bytes, to be compared by how small they make it
// (DESIGN.md, "Choosing the encoding").
#ifndef REFOLD_PACKING_WAYS_H_
#define REFOLD_PACKING_WAYS_H_

#include <cstdint>
#include <span>
#include <string_view>

#include "absl/status/statusor.h"

namespace refold {

struct PackingWay {
  std::string_view name;
  // How many bytes it makes of `data`. Slow, and safe to run at the same time
  // as others.
  absl::StatusOr<uint64_t> (*packed_size)(std::span<const uint8_t> data);
};

// The smallest of the first two and "xz_lc1_lp3_pb3" is what refold does today
// (xz_blocks.h).
std::span<const PackingWay> PackingWays();

}  // namespace refold

#endif  // REFOLD_PACKING_WAYS_H_
