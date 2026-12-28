// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: none was tried, as these run threads, which crux-llvm does not
// have.
#include "refold/in_order.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/notification.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "ringwork/co.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Le;

// Gives the numbers from 0 to before `count`, and keeps what comes back. A
// failure is of the part at which it is to come.
struct Numbers {
  using Part = int;

  Computing &computing;
  int count = 0;
  int read_fails_at = -1;
  int pack_fails_at = -1;
  int write_fails_at = -1;
  absl::AnyInvocable<void(int) const> pack = [](int) {};
  int next = 0;
  std::vector<int> written = {};
  // How many are there from Read to Write, and the most of them.
  std::atomic<int> parts = 0;
  int most_parts = 0;

  absl::StatusOr<std::optional<int>> Read() {
    if (next == read_fails_at) {
      return bedrock::DataLossErrorBuilder() << "read";
    }
    if (next == count) return std::nullopt;
    most_parts = std::max(most_parts, ++parts);
    return next++;
  }
  co::Co<absl::Status> Pack(int &part) {
    if (part == pack_fails_at) {
      co_return bedrock::DataLossErrorBuilder() << "pack";
    }
    co_return co_await computing.Pack(0, [&] { pack(part); });
  }
  absl::Status Write(int &part) {
    --parts;
    if (part == write_fails_at) {
      return bedrock::DataLossErrorBuilder() << "write";
    }
    written.push_back(part);
    return absl::OkStatus();
  }
};

class InOrderTest : public ::testing::Test {
 protected:
  static constexpr int kAtATime = 4;
  static constexpr int kMany = 1000;

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(computing_, Computing::Create(2));
  }

  absl_nullable std::unique_ptr<Computing> computing_;
};

TEST_F(InOrderTest, AllAreWrittenInOrder) {
  for (int count : {0, kMany}) {
    std::vector<int> all(static_cast<size_t>(count));
    absl::c_iota(all, 0);
    Numbers numbers = {.computing = *computing_, .count = count};
    EXPECT_THAT(PackInOrder(*computing_, kAtATime, numbers), IsOk());
    EXPECT_THAT(numbers.written, ElementsAreArray(all));
    EXPECT_THAT(numbers.most_parts, Le(kAtATime));
  }
}

TEST_F(InOrderTest, AFailedReadEndsIt) {
  Numbers numbers = {
      .computing = *computing_, .count = kMany, .read_fails_at = kAtATime - 1};
  EXPECT_THAT(PackInOrder(*computing_, kAtATime, numbers),
              StatusIs(absl::StatusCode::kDataLoss, "read"));
}

TEST_F(InOrderTest, AFailedPackEndsIt) {
  Numbers numbers = {
      .computing = *computing_, .count = kMany, .pack_fails_at = kAtATime - 1};
  EXPECT_THAT(PackInOrder(*computing_, kAtATime, numbers),
              StatusIs(absl::StatusCode::kDataLoss, "pack"));
}

TEST_F(InOrderTest, AFailedWriteIsTheLast) {
  Numbers numbers = {
      .computing = *computing_, .count = kMany, .write_fails_at = 2};
  EXPECT_THAT(PackInOrder(*computing_, kAtATime, numbers),
              StatusIs(absl::StatusCode::kDataLoss, "write"));
  EXPECT_THAT(numbers.written, ElementsAre(0, 1));
}

// The last one: if only one were packed at a time, it would never end.
TEST_F(InOrderTest, OneThatIsPackedEarlyWaits) {
  absl::Notification second_is_packed;
  auto pack = [&](int part) {
    if (part == 1) {
      second_is_packed.Notify();
    } else {
      second_is_packed.WaitForNotification();
    }
  };
  Numbers numbers = {.computing = *computing_, .count = 2, .pack = pack};
  EXPECT_THAT(PackInOrder(*computing_, kAtATime, numbers), IsOk());
  EXPECT_THAT(numbers.written, ElementsAre(0, 1));
}

}  // namespace
}  // namespace refold
