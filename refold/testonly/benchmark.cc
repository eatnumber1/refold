// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/benchmark.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/read_limits.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/form_times.h"

namespace refold {
namespace {

constexpr double kStep = 1.25;
// Of a step. What is no more than this above one is not rounded up to the next,
// or the reference machine itself would often not get 1.
constexpr double kNoStep = 0.2;

double RoundUp(double times) {
  double steps = std::ceil(std::log(times) / std::log(kStep) - kNoStep);
  double rounded = std::pow(kStep, steps);
  // Three digits are enough for people, too.
  return std::ceil(rounded * 1000 - 1e-6) / 1000;
}

}  // namespace

absl::StatusOr<std::vector<Takes>> Benchmark(
    std::span<const Form> forms,
    absl::FunctionRef<absl::StatusOr<std::vector<double>>(const Form &)> time) {
  std::vector<Takes> all;
  for (const Form &form : forms) {
    if (form.reference_seconds <= 0) continue;
    ASSIGN_OR_RETURN(std::vector<double> seconds, time(form));
    if (seconds.empty() || seconds.front() <= 0) {
      return absl::InternalError(
          absl::StrCat("No time was taken for ", form.name));
    }
    if (!AreSteady(seconds)) {
      return absl::AbortedError(
          absl::StrCat("The times of ", form.name, " differ too much, from ",
                       seconds.front(), " s to ", seconds.back(),
                       " s. Try again when the machine has less to do"));
    }
    double times = RoundUp(seconds.front() / form.reference_seconds);
    auto known = absl::c_find_if(all, [&](const Takes &takes) {
      return takes.function == form.function;
    });
    if (known == all.end()) {
      all.push_back({.function = std::string(form.function), .times = times});
    } else {
      known->times = std::max(known->times, times);
    }
  }
  return all;
}

}  // namespace refold
