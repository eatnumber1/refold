// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How long this machine takes for a read of the largest chunks of a function.
#ifndef REFOLD_TESTONLY_FORM_TIMES_H_
#define REFOLD_TESTONLY_FORM_TIMES_H_

#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/testonly/cost_forms.h"

namespace refold {

// Whether the two fastest, which come first, took as long, or nearly.
// Other programs make a run slower by different times, and never faster.
bool AreSteady(std::span<const double> seconds);

// In seconds.
struct ReadSeconds {
  // The processor's, of each read, the fastest first.
  std::vector<double> processor;
  // What went by during the fastest.
  double real = 0;
};
// Of some reads of one byte, by new readers, at that one of the places of
// read_work_test where it takes longest: some more than usual if they are not
// steady. `below`, if it is not empty, is the function that makes the first
// input, from `made_below`.
absl::StatusOr<ReadSeconds> TimeReads(const Made &made,
                                      std::string_view function,
                                      const Made &made_below = {},
                                      std::string_view below = "");

}  // namespace refold

#endif  // REFOLD_TESTONLY_FORM_TIMES_H_
