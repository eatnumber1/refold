// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shares out a limited amount of memory among threads.
#ifndef REFOLD_MEMORY_BUDGET_H_
#define REFOLD_MEMORY_BUDGET_H_

#include <cstdint>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"

namespace refold {

class MemoryBudget {
 public:
  explicit MemoryBudget(uint64_t limit) : limit_(limit), left_(limit) {}

  // Gives its bytes back when it goes.
  class Share {
   public:
    Share(Share &&other) noexcept
        : budget_(std::exchange(other.budget_, nullptr)),
          bytes_(other.bytes_) {}
    Share &operator=(Share &&) = delete;
    Share(const Share &) = delete;
    Share &operator=(const Share &) = delete;
    ~Share();

   private:
    friend class MemoryBudget;
    Share(MemoryBudget &budget, uint64_t bytes)
        : budget_(&budget), bytes_(bytes) {}

    MemoryBudget *absl_nullable budget_;
    uint64_t bytes_;
  };

  uint64_t limit() const { return limit_; }

  // Waits until `bytes` are free. Threads are served in the order they ask, so
  // that a large share is not passed over for ever. kResourceExhausted, at
  // once, if it is more than the limit. A thread that holds a share must not
  // take another.
  absl::StatusOr<Share> Take(uint64_t bytes);

 private:
  const uint64_t limit_;
  absl::Mutex mutex_;
  uint64_t left_ ABSL_GUARDED_BY(mutex_);
  uint64_t next_ticket_ ABSL_GUARDED_BY(mutex_) = 0;
  uint64_t serving_ ABSL_GUARDED_BY(mutex_) = 0;
};

}  // namespace refold

#endif  // REFOLD_MEMORY_BUDGET_H_
