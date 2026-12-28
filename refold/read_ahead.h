// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Bytes that are made in parts (Bytes::PartsFrom), several of them at once: all
// those that one read needs, and those that come next where somebody reads on
// and on.
#ifndef REFOLD_READ_AHEAD_H_
#define REFOLD_READ_AHEAD_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/blocking_pool.h"
#include "bedrock/compute_queue.h"
#include "refold/core/bytes.h"
#include "refold/shared_blocks.h"

namespace refold {

class ReadAheadBytes;

// Threads that make parts, for any number of objects.
class PartThreads {
 public:
  // With none, whoever reads makes what it needs, one part after the other.
  // Nothing is read ahead for somebody who read less than `begins_after` bytes
  // on end, as a program does that looks at the beginning of each file.
  explicit PartThreads(size_t count, uint64_t begins_after = uint64_t{1} << 20);
  // After all objects that use it.
  ~PartThreads() = default;
  PartThreads(const PartThreads &) = delete;
  PartThreads &operator=(const PartThreads &) = delete;
  PartThreads(PartThreads &&) = delete;
  PartThreads &operator=(PartThreads &&) = delete;

 private:
  friend class ReadAheadBytes;

  // It belongs to its object, which keeps it while it waits or runs and while a
  // read takes its bytes.
  struct Part {
    uint64_t begin = 0;
    size_t size = 0;
    // Whether a read waits for it. The others may be given up.
    bool is_needed = false;
    // At first nobody is to make it. Then it is in the queue, where its task
    // may be about to run.
    enum class State : uint8_t { kNew, kWaits, kRuns, kDone };
    State state = State::kNew;
    std::optional<bedrock::ComputeQueue::Task> task;
    // How many reads take its bytes from here once it is done.
    size_t readers = 0;
    // Once it is done.
    absl::Status status;
    std::vector<uint8_t> data;
  };

  // Null if there are no threads. The first part that is for the queue makes
  // it, as the other processes have to be begun while there is one thread.
  bedrock::ComputeQueue *absl_nullable Queue()
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  // Whether nobody makes `part`, nor will.
  bool TakeBack(Part &part) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  const size_t count_;
  const uint64_t begins_after_;
  // The parts that were read last.
  SharedBlocks kept_;
  absl::Mutex mutex_;
  // A part is done.
  absl::CondVar has_part_;
  std::unique_ptr<bedrock::BlockingPool> pool_ ABSL_GUARDED_BY(mutex_);
  // Its end waits for the tasks, which use the others here.
  std::optional<bedrock::ComputeQueue> queue_ ABSL_GUARDED_BY(mutex_);
};

// Several threads may read `source` at once, and it takes no thread of
// `threads` for good. Where it has no parts, or very large ones, it is read as
// it is, by one thread at a time. `stop` is called at the end: what others
// still read of `source` should fail soon then, as the destructor waits for it.
// `threads` must outlive this.
std::unique_ptr<const Bytes> ReadAhead(std::unique_ptr<const Bytes> source,
                                       PartThreads &threads,
                                       std::function<void()> stop);

}  // namespace refold

#endif  // REFOLD_READ_AHEAD_H_
