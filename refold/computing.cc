// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/computing.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/blocking_pool.h"
#include "bedrock/compute_line.h"
#include "bedrock/compute_queue.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/memory_limit.h"
#include "ringwork/co.h"
#include "ringwork/compute.h"
#include "ringwork/inbox.h"
#include "ringwork/loop_io.h"
#include "ringwork/make_loop_io.h"
#include "ringwork/pool.h"
#include "ringwork/status_macros.h"
#include "ringwork/turns.h"

namespace refold {

absl::StatusOr<absl_nonnull std::unique_ptr<Computing>> Computing::Create(
    std::optional<size_t> cores, std::optional<uint64_t> memory) {
  ASSIGN_OR_RETURN(std::unique_ptr<bedrock::BlockingPool> pool,
                   bedrock::BlockingPool::Create("refold"));
  // The constructor is private.
  return std::unique_ptr<Computing>(new Computing(
      std::move(pool),
      std::max<size_t>(cores.value_or(std::thread::hardware_concurrency()), 1),
      memory.value_or(MemoryLimit() / 2)));
}

Computing::Computing(absl_nonnull std::unique_ptr<bedrock::BlockingPool> pool,
                     size_t cores, uint64_t memory)
    : cores_(cores),
      memory_(memory),
      pool_(std::move(pool)),
      queue_(*pool_, {{{.tasks = cores, .bytes = memory},
                       {.tasks = cores, .bytes = memory},
                       {.tasks = cores, .bytes = memory}}}) {}

namespace {

// Runs what waits for another thread when there is no loop to do it.
class WithoutLoop {
 public:
  // From any thread: there is something to do.
  void Wake() {
    absl::MutexLock lock(mutex_);
    is_woken_ = true;
  }

  // Runs all that has an answer or was put off, once there is some.
  void RunOnce(co::Inbox &inbox, co::Turns &turns) {
    if (!turns.any_put_off()) {
      absl::MutexLock lock(mutex_);
      mutex_.Await(absl::Condition(&is_woken_));
      is_woken_ = false;
    }
    inbox.FinishAnswered();
    turns.RunPutOff();
  }

 private:
  absl::Mutex mutex_;
  bool is_woken_ ABSL_GUARDED_BY(mutex_) = false;
};

}  // namespace

absl::Status Computing::Run(co::Co<absl::Status> task) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor answered,
                   bedrock::syscalls::eventfd(0));
  WithoutLoop without_loop;
  co::Inbox inbox([&answered, &without_loop] {
    without_loop.Wake();
    // It fails only when its number is full, which wakes too (eventfd(2)).
    bedrock::LogIfFailed(bedrock::syscalls::eventfd_write(answered, 1),
                         "that a call has ended");
  });
  co::PoolIo blocking(*pool_, inbox);
  // A few operations at a time: more wait in the ring's own list.
  constexpr unsigned kEntries = 8;
  ASSIGN_OR_RETURN(std::unique_ptr<co::LoopIo> loop,
                   co::MakeLoopIo(kEntries, blocking, answered,
                                  [&inbox] { inbox.FinishAnswered(); }));
  co::Request<absl::Status> request(
      // It cannot be moved.
      *loop, co::Co<absl::Status>(task.Release()));
  std::optional<absl::Status> &result = request.result();
  absl::Status looped = absl::OkStatus();
  request.Start();
  while (!result.has_value() && looped.ok()) looped = loop->RunOnce();
  if (looped.ok() && result.has_value()) return *std::move(result);
  // What is in flight would write to what is gone, so it has to end first. It
  // is all on other threads: nothing here waits for a file by the loop.
  request.Cancel();
  while (!result.has_value()) without_loop.RunOnce(inbox, loop->turns());
  return looped;
}

co::Co<absl::Status> Computing::Pack(uint64_t memory,
                                     absl::FunctionRef<void()> call) {
  co_return co_await co::Compute(queue_, bedrock::Urgency::kBackground, memory,
                                 call);
}

co::Co<absl::Status> Computing::PackEach(uint64_t memory, size_t count,
                                         absl::FunctionRef<void(size_t)> call) {
  co_return co_await PackFrom(0, memory, count, call);
}

// WhenAll takes a fixed number of coroutines.
// NOLINTNEXTLINE(misc-no-recursion): the depth is how many run side by side.
co::Co<absl::Status> Computing::PackFrom(size_t first, uint64_t memory,
                                         size_t count,
                                         absl::FunctionRef<void(size_t)> call) {
  if (first == count) co_return absl::OkStatus();
  auto [packed, others] =
      co_await co::WhenAll(Pack(memory, [&] { call(first); }),
                           PackFrom(first + 1, memory, count, call));
  CO_RETURN_IF_ERROR(packed);
  co_return others;
}

}  // namespace refold
