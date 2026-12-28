// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A Computing whose loop fails while a call is in flight.
//
// No proof: none was tried, as this runs threads, which crux-llvm does not
// have.
#include <atomic>
#include <memory>
#include <optional>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "ringwork/co.h"
#include "ringwork/inbox.h"
#include "ringwork/io.h"
#include "ringwork/loop_io.h"
#include "ringwork/status_macros.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Eq;

// Set once the calls that are in flight have begun, and once one was cancelled.
std::atomic<bool> g_blocking_begun = false;
std::atomic<bool> g_computing_begun = false;
std::atomic<bool> g_cancelled = false;

void Set(std::atomic<bool> &flag) {
  flag.store(true);
  flag.notify_all();
}

// Fails once both calls have begun.
class FailingLoop final : public co::LoopIo {
 public:
  explicit FailingLoop(co::Io &blocking) : blocking_(blocking) {}

  std::optional<int> Submit(co::Operation &operation) override {
    return blocking_.Submit(operation);
  }
  void Cancel(co::Operation &operation) override {
    blocking_.Cancel(operation);
    Set(g_cancelled);
  }
  co::Inbox &inbox() override { return blocking_.inbox(); }

  absl::Status RunOnce() override {
    g_blocking_begun.wait(false);
    g_computing_begun.wait(false);
    return bedrock::InternalErrorBuilder() << "no loop";
  }

 private:
  co::Io &blocking_;
};

}  // namespace

using MadeLoop = absl::StatusOr<std::unique_ptr<co::LoopIo>>;
using OnWake = absl::AnyInvocable<void()>;

// co::MakeLoopIo, which the linker sends here.
// NOLINTBEGIN(misc-use-internal-linkage): the linker has to see it.
MadeLoop
FakeMakeLoopIo(unsigned entries, co::Io &blocking, const bedrock::FileDescriptor &wake, OnWake on_wake) __asm__(
    "__wrap__ZN2co10MakeLoopIoEjRNS_2IoERKN7bedrock14FileDescriptor"
    "EN4absl12lts_2026081712AnyInvocableIFvvEEE");
// NOLINTEND(misc-use-internal-linkage)
MadeLoop FakeMakeLoopIo(unsigned /*entries*/, co::Io &blocking,
                        const bedrock::FileDescriptor & /*wake*/,
                        OnWake /*on_wake*/) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit bedrock::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls__ZN2co10MakeLoopIoEjRNS_"
          "2IoERKN7bedrock14FileDescriptor"
          "EN4absl12lts_2026081712AnyInvocableIFvvEEE"){
          bedrock::WrapperScope::kSuite, ""};
  calls.Fired();
  return std::make_unique<FailingLoop>(blocking);
}

namespace {

// What the calls do, by their own account.
struct Calls {
  std::atomic<int> ended = 0;
  std::atomic<bool> queued_ran = false;
};

// It does not end before it knows of the failure.
void Call(std::atomic<bool> &begun, Calls &calls) {
  Set(begun);
  g_cancelled.wait(false);
  ++calls.ended;
}

co::Co<absl::Status> Blocks(Calls &calls) {
  absl::StatusOr<int> made = co_await co::Blocking([&] {
    Call(g_blocking_begun, calls);
    return 0;
  });
  co_return made.status();
}

co::Co<absl::Status> RunAll(Computing &computing, Calls &calls) {
  auto [blocked, packed, queued] = co_await co::WhenAll(
      Blocks(calls), computing.Pack(1, [&] { Call(g_computing_begun, calls); }),
      computing.Pack(1, [&] { calls.queued_ran.store(true); }));
  CO_RETURN_IF_ERROR(blocked);
  CO_RETURN_IF_ERROR(packed);
  co_return queued;
}

// Or they would write to what is gone. What has not begun never does.
TEST(ComputingFailedTest, WhatIsInFlightEndsBeforeRunReturns) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Computing> computing,
                       Computing::Create(1));
  Calls calls;
  EXPECT_THAT(computing->Run(RunAll(*computing, calls)),
              StatusIs(absl::StatusCode::kInternal, "no loop"));
  EXPECT_THAT(calls.ended.load(), Eq(2));
  EXPECT_FALSE(calls.queued_ran.load());
}

}  // namespace
}  // namespace refold
