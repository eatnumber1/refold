// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs coroutines whose work takes several cores, for code that is none.
#ifndef REFOLD_COMPUTING_H_
#define REFOLD_COMPUTING_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/blocking_pool.h"
#include "bedrock/compute_queue.h"
#include "ringwork/co.h"

namespace refold {

// Threads for calls that block and for those that compute, of which no more run
// at a time than there are cores and memory for. A program needs one. Several
// threads may use it at once.
class Computing {
 public:
  // For all cores of the machine, or for `cores`; and for half of the memory
  // that the process may take, or for `memory` bytes.
  static absl::StatusOr<absl_nonnull std::unique_ptr<Computing>> Create(
      std::optional<size_t> cores = std::nullopt,
      std::optional<uint64_t> memory = std::nullopt);
  Computing(const Computing &) = delete;
  Computing &operator=(const Computing &) = delete;
  Computing(Computing &&) = delete;
  Computing &operator=(Computing &&) = delete;
  ~Computing() = default;

  // Runs `task` on this thread, and returns what it gives.
  absl::Status Run(co::Co<absl::Status> task);

  // Waits for `call`, which takes `memory` bytes, on a thread of its own, once
  // there is room for it. An error means that it was cancelled first.
  co::Co<absl::Status> Pack(uint64_t memory, absl::FunctionRef<void()> call);

  // The same for the calls with 0 to `count` - 1, side by side. Each takes
  // `memory` bytes.
  co::Co<absl::Status> PackEach(uint64_t memory, size_t count,
                                absl::FunctionRef<void(size_t)> call);

  // How many calls of Pack run at a time if there is memory for them.
  size_t cores() const { return cores_; }
  // How many parts to have at once that take `memory` bytes each, with what
  // they are packed from and to: one for each core, if there is memory for
  // them.
  size_t PartsAtOnce(uint64_t memory) const {
    return static_cast<size_t>(
        std::clamp<uint64_t>(memory_ / memory, 1, cores_));
  }

 private:
  // PackEach, for those from `first` on.
  co::Co<absl::Status> PackFrom(size_t first, uint64_t memory, size_t count,
                                absl::FunctionRef<void(size_t)> call);

  Computing(absl_nonnull std::unique_ptr<bedrock::BlockingPool> pool,
            size_t cores, uint64_t memory);

  const size_t cores_;
  const uint64_t memory_;
  const absl_nonnull std::unique_ptr<bedrock::BlockingPool> pool_;
  bedrock::ComputeQueue queue_;
};

}  // namespace refold

#endif  // REFOLD_COMPUTING_H_
