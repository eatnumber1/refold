// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Objects put one after another. The only record of where a part lies is the
// end of the one before it, so a gap or an overlap cannot be written down.
#ifndef REFOLD_CORE_JOIN_H_
#define REFOLD_CORE_JOIN_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// The parts that may still be the one looked for: from `first` to before
// `last`.
struct PartRange {
  size_t first = 0;
  size_t last = 0;
};

// One turn of the search for the part that holds an offset, in a `range` that
// is not empty: it looks at the part Middle(range), and Narrow leaves out what
// the answer rules out.
size_t Middle(PartRange range);
PartRange Narrow(PartRange range, bool middle_ends_beyond_offset);

// The index of the first of `ends`, which ascend, that is greater than
// `offset`; ends.size() if none is.
size_t FindPart(std::span<const uint64_t> ends, uint64_t offset);

// Where a part of `size` bytes ends that begins at `begin`. nullopt if 64 bits
// cannot say it.
std::optional<uint64_t> EndOfPart(uint64_t begin, uint64_t size);

// What is left of a read of the whole: `left` bytes from `offset`.
struct JoinedRead {
  uint64_t offset = 0;
  uint64_t left = 0;

  // The next turn, in the part from `begin` to `end`, which holds `offset` or
  // ends there: the read takes the bytes from `from` in the part.
  struct Turn {
    uint64_t from = 0;
    uint64_t count = 0;
  };
  Turn Step(uint64_t begin, uint64_t end);
};

// The bytes of `parts` in their order. kOutOfRange if 64 bits cannot count
// them.
absl::StatusOr<std::unique_ptr<const Bytes>> Join(
    std::vector<std::unique_ptr<const Bytes>> parts);
// The same of parts that must outlive it.
absl::StatusOr<std::unique_ptr<const Bytes>> Join(
    std::span<const Bytes *absl_nonnull const> parts);

// For those that still share them.
absl::StatusOr<std::shared_ptr<const Bytes>> Join(
    std::vector<std::shared_ptr<const Bytes>> parts);

}  // namespace refold

#endif  // REFOLD_CORE_JOIN_H_
