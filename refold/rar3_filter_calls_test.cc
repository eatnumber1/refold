// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_filter_calls.h"

#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using absl_testing::StatusIs;

// The decoder's tests have good calls. It takes as many bytes as a call says,
// so none of these come from it.
TEST(Rar3FilterCallsTest, RefusesCallsOfTheWrongSize) {
  const std::vector<std::vector<uint8_t>> calls = {
      {},           {0x00},    {0x01, 0, 0, 0}, {0x06},
      {0x06, 0, 0}, {0x07, 0}, {0x07, 0, 9}};
  for (const std::vector<uint8_t> &call : calls) {
    Rar3FilterCalls filter_calls;
    EXPECT_THAT(filter_calls.Read(call, 0),
                StatusIs(absl::StatusCode::kDataLoss))
        << call.size();
  }
}

}  // namespace
}  // namespace refold
