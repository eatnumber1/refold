// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/memory_budget.h"

#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"

namespace refold {

MemoryBudget::Share::~Share() {
  if (budget_ == nullptr) return;
  absl::MutexLock lock(budget_->mutex_);
  budget_->left_ += bytes_;
}

absl::StatusOr<MemoryBudget::Share> MemoryBudget::Take(uint64_t bytes) {
  if (bytes > limit_) {
    return absl::ResourceExhaustedError(absl::StrCat(
        "It takes ", bytes, " bytes of memory, and the limit is ", limit_));
  }
  absl::MutexLock lock(mutex_);
  uint64_t ticket = next_ticket_++;
  auto served = [&]() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    return serving_ == ticket && left_ >= bytes;
  };
  mutex_.Await(absl::Condition(&served));
  ++serving_;
  left_ -= bytes;
  return Share(*this, bytes);
}

}  // namespace refold
