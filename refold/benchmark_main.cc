// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measures this machine for a store that it is to read, and notes in the limits
// of the store how long each function takes (refold/testonly/benchmark.h). It
// takes a quarter of an hour.
#include <cstddef>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/recipe.h"
#include "refold/read_limits.h"
#include "refold/store.h"
#include "refold/testonly/benchmark.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/form_times.h"

namespace refold {
namespace {

absl::StatusOr<std::vector<double>> TimeForm(const Form &form) {
  ASSIGN_OR_RETURN(
      Made made, form.make_whole == nullptr ? form.make(1) : form.make_whole());
  ASSIGN_OR_RETURN(ReadSeconds seconds, TimeReads(made, form.function));
  absl::FPrintF(stderr, "%s, %s: %.3f s, on the reference machine %.3f s\n",
                form.name, form.function, seconds.processor.front(),
                form.reference_seconds);
  return std::move(seconds.processor);
}

absl::StatusOr<ReadLimits> LimitsOf(const Store &store) {
  ASSIGN_OR_RETURN(std::string text, store.ReadLimitsFile());
  return ParseReadLimits(text);
}

absl::Status Run(const std::string &path) {
  auto open = [&] {
    return Store::Open(path, FunctionsHere(), Store::IfMissing::kFail);
  };
  {
    // What is wrong with it is said before the minutes, and nobody has to wait
    // for the store meanwhile.
    ASSIGN_OR_RETURN(std::unique_ptr<Store> store, open());
    RETURN_IF_ERROR(LimitsOf(*store).status());
  }
  ASSIGN_OR_RETURN(std::vector<Takes> takes, Benchmark(CostForms(), TimeForm));
  ASSIGN_OR_RETURN(std::unique_ptr<Store> store, open());
  ASSIGN_OR_RETURN(ReadLimits limits, LimitsOf(*store));
  limits.takes = std::move(takes);
  std::string text = ReadLimitsText(limits);
  RETURN_IF_ERROR(store->WriteLimitsFile(text));
  absl::PrintF("%s", text);
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  absl::Status status =
      absl::InvalidArgumentError("usage: benchmark DIRECTORY-OF-THE-STORE");
  if (arguments.size() == 2) status = refold::Run(arguments[1]);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "benchmark: %s\n", status.ToString());
  return 1;
}
