// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a counted_test counts of a read (refold/testonly/read_cost.h). It is
// here so that other programs can have the forms without the meter, which puts
// functions of its own in the place of malloc and memcpy.
#ifndef REFOLD_TESTONLY_COST_H_
#define REFOLD_TESTONLY_COST_H_

#include <cstdint>

namespace refold {

struct Cost {
  uint64_t steps = 0;
  uint64_t copied = 0;
  uint64_t most_memory = 0;
  // Of the inputs.
  uint64_t input_bytes = 0;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_COST_H_
