// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a read costs the same however large the object is, for every function
// that makes an object of normal mode (DESIGN.md, "Constant cost"). What a read
// does is counted, and not timed. read_work_test says how much it may be.
#include "refold/testonly/read_cost.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/cost.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

TEST(ReadCostTest, EveryFunctionOfNormalModeIsMeasured) {
  std::set<std::string> found;
  for (const auto &function : FunctionsHere()) {
    if (function->is_deep()) continue;
    std::string name = NameOf(*function);
    found.insert(name);
    EXPECT_TRUE(absl::c_any_of(
        CostForms(), [&](const Form &form) { return form.function == name; }))
        << name << " has nothing in CostForms that makes it";
  }
  for (const Form &form : CostForms()) {
    EXPECT_TRUE(found.contains(std::string(form.function))) << form.function;
  }
}

class ReadCostTest : public testing::TestWithParam<Form> {};

TEST_P(ReadCostTest, DoesNotGrow) {
  const Function *function = FindFunction(GetParam().function);
  ASSERT_NE(function, nullptr);
  std::vector<Cost> open;
  std::vector<Cost> read;
  for (size_t times : {size_t{1}, size_t{8}}) {
    ASSERT_OK_AND_ASSIGN(Made made, GetParam().make(times));
    ASSERT_OK_AND_ASSIGN(ReadCost cost,
                         MeasureReads(*function, made.parameters,
                                      Borrow(InputsOf(made)), times));
    // An index is a small part of what there is.
    uint64_t input_bytes = 0;
    for (const std::string &input : made.inputs) input_bytes += input.size();
    EXPECT_LE(cost.open.input_bytes, input_bytes / 8);
    open.push_back(cost.open);
    read.push_back(cost.read);
  }
  Known known = GetParam().known;
  bool open_grows = known == Known::kOpenGrows || known == Known::kBothGrow;
  bool read_grows = known == Known::kReadGrows || known == Known::kBothGrow;
  constexpr std::string_view kNoLonger =
      "It no longer grows: say so in CostForms.";
  std::string growing = GrowingParts(open);
  if (open_grows) {
    EXPECT_NE(growing, "") << kNoLonger;
  } else {
    EXPECT_EQ(growing, "") << "to open it";
  }
  // The larger one may be so much more.
  read.front().steps += GetParam().search.steps;
  read.front().copied += GetParam().search.copied;
  read.front().most_memory += GetParam().search.most_memory;
  read.front().input_bytes += GetParam().search.input_bytes;
  growing = GrowingParts(read);
  if (read_grows) {
    EXPECT_NE(growing, "") << kNoLonger;
  } else {
    EXPECT_EQ(growing, "") << "to read it";
  }
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadCostTest, testing::ValuesIn(CostForms()),
                         [](const testing::TestParamInfo<Form> &form) {
                           return std::string(form.param.name);
                         });

}  // namespace
}  // namespace refold
