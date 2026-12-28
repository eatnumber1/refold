// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a read costs little enough to use the files (DESIGN.md, "Constant
// cost"): of each function of normal mode, and of archives that are packed
// again from what is made itself. What it does is counted, and not timed. The
// chunks are as large as refold makes them.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/read_cost.h"

namespace refold {
namespace {

using ::testing::AnyOf;

constexpr uint64_t kMillion = 1'000'000;
// Of an object's size.
constexpr std::array kPlaces = {0.1, 0.3, 0.5, 0.7, 0.9};

// Of the places, the most. Each has new readers, which have nothing at hand.
absl::StatusOr<uint64_t> MostSteps(
    const Function &function, const Made &made,
    absl::FunctionRef<
        absl::StatusOr<std::vector<std::shared_ptr<const Bytes>>>()>
        inputs) {
  uint64_t steps = 0;
  for (double place : kPlaces) {
    ASSIGN_OR_RETURN(std::vector<std::shared_ptr<const Bytes>> opened,
                     inputs());
    ASSIGN_OR_RETURN(ReadCost cost, MeasureRead(function, made.parameters,
                                                Borrowed(opened), place));
    steps = std::max(steps, cost.read.steps);
  }
  return steps;
}

void ExpectWithin(uint64_t steps, uint64_t most_million) {
  EXPECT_LE(steps, most_million * kMillion);
  // A limit that is far too high would hide what gets slower.
  if (most_million > 1) EXPECT_GE(steps, most_million * kMillion / 2);
}

class ReadWorkTest : public testing::TestWithParam<Form> {};

TEST_P(ReadWorkTest, IsLittleEnough) {
  const Form &form = GetParam();
  if (form.most_million_steps == 0) {
    ASSERT_THAT(form.known, AnyOf(Known::kReadGrows, Known::kBothGrow))
        << "It needs a limit.";
    GTEST_SKIP() << "Its reads grow.";
  }
  std::shared_ptr<const Function> function = FindFunction(form.function);
  ASSERT_NE(function, nullptr);
  ASSERT_OK_AND_ASSIGN(
      Made made, form.make_whole == nullptr ? form.make(1) : form.make_whole());
  ASSERT_OK_AND_ASSIGN(uint64_t steps, MostSteps(*function, made, [&] {
                         return InputsOf(made);
                       }));
  ExpectWithin(steps, form.most_million_steps);
}

// A read opens some objects, one made from another, and has this for each.
constexpr uint64_t kMostMillionToOpen = 110;

// An index that is read as a whole has a largest size. As it is read once from
// front to back, what the largest takes follows from two small ones.
TEST_P(ReadWorkTest, TheLargestIndexIsOpenedSoonEnough) {
  const Form &form = GetParam();
  if (form.known != Known::kOpenGrows && form.known != Known::kBothGrow) {
    ASSERT_EQ(form.index.most, 0);
    GTEST_SKIP() << "It does not grow.";
  }
  ASSERT_NE(form.index.most, 0) << "It needs a largest size.";
  std::shared_ptr<const Function> function = FindFunction(form.function);
  ASSERT_NE(function, nullptr);
  std::vector<uint64_t> steps;
  for (size_t times : {size_t{1}, size_t{8}}) {
    ASSERT_OK_AND_ASSIGN(Made made, form.make(times));
    ASSERT_OK_AND_ASSIGN(ReadCost cost,
                         MeasureReads(*function, made.parameters,
                                      Borrowed(InputsOf(made)), times));
    steps.push_back(cost.open.steps);
  }
  // Were it more than in proportion, no two would tell of a third.
  ASSERT_LE(steps[1], 8 * steps[0] + 8 * steps[0] / 10);
  uint64_t each = (steps[1] - steps[0]) / (7 * form.index.entries) + 1;
  EXPECT_LE(each * form.index.most, kMostMillionToOpen * kMillion);
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadWorkTest, testing::ValuesIn(CostForms()),
                         [](const testing::TestParamInfo<Form> &form) {
                           return std::string(form.param.name);
                         });

class ReadFormOnFormTest : public testing::TestWithParam<FormOnForm> {};

// Most of these take longer than a read should (DESIGN.md). They may only get
// less.
TEST_P(ReadFormOnFormTest, IsNoMoreThanItWas) {
  const FormOnForm &form = GetParam();
  std::shared_ptr<const Function> below = FindFunction(form.below);
  std::shared_ptr<const Function> function = FindFunction(form.function);
  ASSERT_NE(below, nullptr);
  ASSERT_NE(function, nullptr);
  ASSERT_OK_AND_ASSIGN(Made made_below, form.make_below());
  auto open_below = [&] {
    return OpenKeeping(below, made_below.parameters, InputsOf(made_below));
  };
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> contents, open_below());
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*contents));
  ASSERT_OK_AND_ASSIGN(Made made, form.make(bytes));
  ASSERT_TRUE(made.inputs[0] == bytes);
  ASSERT_OK_AND_ASSIGN(
      uint64_t steps,
      MostSteps(
          *function, made,
          [&]() -> absl::StatusOr<std::vector<std::shared_ptr<const Bytes>>> {
            std::vector<std::shared_ptr<const Bytes>> inputs = InputsOf(made);
            ASSIGN_OR_RETURN(inputs[0], open_below());
            return inputs;
          }));
  ExpectWithin(steps, form.most_million_steps);
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadFormOnFormTest,
                         testing::ValuesIn(CostFormsOnForms()),
                         [](const testing::TestParamInfo<FormOnForm> &form) {
                           return std::string(form.param.name);
                         });

}  // namespace
}  // namespace refold
