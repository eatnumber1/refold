// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// With times that are given, as those of a real machine differ. Tests and not
// proofs: the numbers go through logarithms, which crux-llvm does not know.
#include "refold/testonly/benchmark.h"

#include <array>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/read_limits.h"
#include "refold/testonly/cost_forms.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::DoubleEq;
using ::testing::ElementsAre;
using ::testing::ExplainMatchResult;
using ::testing::Field;

// Of what the function takes.
MATCHER_P2(IsTakes, function, times, "") {
  return ExplainMatchResult(AllOf(Field(&Takes::function, function),
                                  Field(&Takes::times, DoubleEq(times))),
                            arg, result_listener);
}

constexpr std::array kForms = {
    Form{.name = "Quick", .function = "quick 1", .make = nullptr},
    Form{.name = "Sound",
         .function = "sound 2",
         .make = nullptr,
         .reference_seconds = 2},
    Form{.name = "LongSound",
         .function = "sound 2",
         .make = nullptr,
         .reference_seconds = 4},
    Form{.name = "Photo",
         .function = "photo 1",
         .make = nullptr,
         .reference_seconds = 1}};

// The machine takes `times` as long as the reference machine.
absl::StatusOr<std::vector<Takes>> OnMachine(double times) {
  return Benchmark(
      kForms, [&](const Form &form) -> absl::StatusOr<std::vector<double>> {
        double seconds = form.reference_seconds * times;
        return std::vector{seconds, seconds * 1.04, seconds * 9};
      });
}

TEST(BenchmarkTest, RoundsUpInCoarseSteps) {
  for (const auto &[times, rounded] : {std::pair(1.0, 1.0),
                                       {1.04, 1.0},
                                       {1.1, 1.25},
                                       {0.97, 1.0},
                                       {0.8, 0.8},
                                       {0.6, 0.64},
                                       {3.0, 3.052}}) {
    EXPECT_THAT(OnMachine(times),
                IsOkAndHolds(ElementsAre(IsTakes("sound 2", rounded),
                                         IsTakes("photo 1", rounded))))
        << times;
  }
}

TEST(BenchmarkTest, AFunctionIsAsSlowAsItsSlowestForm) {
  for (std::string_view slow : {"Sound", "LongSound"}) {
    EXPECT_THAT(
        Benchmark(kForms,
                  [&](const Form &form) -> absl::StatusOr<std::vector<double>> {
                    double times = form.name == slow ? 1.25 : 0.8;
                    return std::vector(2, form.reference_seconds * times);
                  }),
        IsOkAndHolds(
            ElementsAre(IsTakes("sound 2", 1.25), IsTakes("photo 1", 0.8))));
  }
}

TEST(BenchmarkTest, KeepsNothingOfABusyMachine) {
  auto with = [](std::vector<double> seconds) {
    return Benchmark(kForms, [&](const Form &) { return seconds; }).status();
  };
  EXPECT_THAT(with({2, 2.3, 2.3}), StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(with({2}), StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(with({}), StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(with({0, 0, 0}), StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
}  // namespace refold
