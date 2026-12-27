// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/memory_budget.h"

#include <cstdint>
#include <optional>
#include <thread>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/notification.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

TEST(MemoryBudgetTest, RefusesAtOnceWhatWillNeverFit) {
  MemoryBudget budget(100);
  EXPECT_THAT(budget.Take(101), StatusIs(absl::StatusCode::kResourceExhausted));
  EXPECT_THAT(budget.Take(100), IsOk());
  // The first share is gone, and its bytes are free.
  EXPECT_THAT(budget.Take(100), IsOk());
}

TEST(MemoryBudgetTest, AShareWaitsUntilItsBytesAreFree) {
  MemoryBudget budget(100);
  std::optional<absl::StatusOr<MemoryBudget::Share>> first = budget.Take(60);
  ASSERT_THAT(*first, IsOk());
  bool released = false;
  absl::Notification asking;
  std::thread other([&] {
    asking.Notify();
    EXPECT_THAT(budget.Take(41), IsOk());
    EXPECT_TRUE(released);
  });
  asking.WaitForNotification();
  released = true;
  first.reset();
  other.join();
}

}  // namespace
}  // namespace refold
