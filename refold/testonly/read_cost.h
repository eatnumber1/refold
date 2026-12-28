// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a read costs more of a larger object (DESIGN.md, "Constant cost"), by
// what it does, which a counted_test counts (refold/testonly/work_meter.h).
#ifndef REFOLD_TESTONLY_READ_COST_H_
#define REFOLD_TESTONLY_READ_COST_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

struct Cost {
  uint64_t steps = 0;
  uint64_t copied = 0;
  uint64_t most_memory = 0;
  // Of the inputs.
  uint64_t input_bytes = 0;
};

// Of one object. Each number is the largest of some places, where a new reader,
// which has nothing at hand, reads one byte.
struct ReadCost {
  uint64_t object_bytes = 0;
  Cost open;
  // Without what opening took.
  Cost read;
};

// Of a new reader that reads one byte, at `place` times the size of the object.
absl::StatusOr<ReadCost> MeasureRead(const Function &function,
                                     std::string_view parameters, Inputs inputs,
                                     double place, size_t bytes = 1);

// Of an object that is `times` the same thing, one after another. The places
// are the same ones in the first, the last and some others of these, so that
// only what grows makes a difference.
absl::StatusOr<ReadCost> MeasureReads(const Function &function,
                                      std::string_view parameters,
                                      Inputs inputs, size_t times);

// Which numbers of the last of `costs`, those of the largest object, are more
// than those of the first: "steps 10 to 80, memory 100 to 800". "" if none is.
// It passes over a few, which the logarithm of the size may add.
std::string GrowingParts(std::span<const Cost> costs);

}  // namespace refold

#endif  // REFOLD_TESTONLY_READ_COST_H_
