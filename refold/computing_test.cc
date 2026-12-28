// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: none was tried, as these run threads, which crux-llvm does not
// have.
#include "refold/computing.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/base/thread_annotations.h"
#include "absl/status/status_matchers.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;

constexpr uint64_t kMuch = uint64_t{1} << 40;

// How many run at once.
class Running {
 public:
  // Waits until `wanted` run, if so many have not run at once before.
  void Run(size_t wanted) {
    absl::MutexLock lock(mutex_);
    ++now_;
    most_ = std::max(most_, now_);
    auto enough = [&]() ABSL_SHARED_LOCKS_REQUIRED(mutex_) {
      return most_ >= wanted;
    };
    mutex_.Await(absl::Condition(&enough));
    --now_;
  }
  size_t most() const {
    absl::MutexLock lock(mutex_);
    return most_;
  }

 private:
  mutable absl::Mutex mutex_;
  size_t now_ ABSL_GUARDED_BY(mutex_) = 0;
  size_t most_ ABSL_GUARDED_BY(mutex_) = 0;
};

// How many of 200 calls of `memory` bytes each run at once. It ends only if
// there are `wanted`.
size_t MostAtOnce(Computing &computing, uint64_t memory, size_t wanted) {
  Running running;
  EXPECT_THAT(computing.Run(computing.PackEach(
                  memory, 200, [&](size_t) { running.Run(wanted); })),
              IsOk());
  return running.most();
}

TEST(ComputingTest, AsManyRunAsThereAreCores) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Computing> computing,
                       Computing::Create(3, kMuch));
  EXPECT_THAT(MostAtOnce(*computing, 1, 3), Eq(3U));
  EXPECT_THAT(computing->PartsAtOnce(1), Eq(3U));
}

TEST(ComputingTest, NoMoreRunThanThereIsMemoryFor) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Computing> computing,
                       Computing::Create(4, 20));
  EXPECT_THAT(MostAtOnce(*computing, 10, 2), Eq(2U));
  EXPECT_THAT(computing->PartsAtOnce(10), Eq(2U));
  // One runs in any case.
  EXPECT_THAT(MostAtOnce(*computing, 21, 1), Eq(1U));
  EXPECT_THAT(computing->PartsAtOnce(21), Eq(1U));
}

}  // namespace
}  // namespace refold
