// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How long the functions take on this machine, compared with the reference
// machine (docs/performance.md), so that a store that this machine reads gets
// forms that are fast enough on it. It needs files of each format, which are
// made up, as those of the tests are.
#ifndef REFOLD_TESTONLY_BENCHMARK_H_
#define REFOLD_TESTONLY_BENCHMARK_H_

#include <span>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "refold/read_limits.h"
#include "refold/testonly/cost_forms.h"

namespace refold {

// `time` gives the seconds of some reads of a form, the fastest first
// (refold/testonly/form_times.h). It is called for those that have a time of
// the reference machine. A function takes as long as the slowest of its forms.
//
// The numbers are rounded up, to 1, 1.25, 1.25 * 1.25 and so on, or down from 1
// likewise. So small differences between two runs seldom change how files are
// stored.
//
// kAborted if the times of a form are not steady, as may be while other
// programs are busy.
absl::StatusOr<std::vector<Takes>> Benchmark(
    std::span<const Form> forms,
    absl::FunctionRef<absl::StatusOr<std::vector<double>>(const Form &)> time);

}  // namespace refold

#endif  // REFOLD_TESTONLY_BENCHMARK_H_
