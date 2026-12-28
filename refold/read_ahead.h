// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Bytes that are made in parts (Bytes::PartsFrom), several of them at once: all
// those that one read needs, and those that come next where somebody reads on
// and on.
#ifndef REFOLD_READ_AHEAD_H_
#define REFOLD_READ_AHEAD_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/thread.h"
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
  ~PartThreads();
  PartThreads(const PartThreads &) = delete;
  PartThreads &operator=(const PartThreads &) = delete;

 private:
  friend class ReadAheadBytes;

  // It belongs to its owner, which keeps it while it waits or runs and while a
  // read takes its bytes.
  struct Part {
    const ReadAheadBytes *owner = nullptr;
    uint64_t begin = 0;
    size_t size = 0;
    // Whether a read waits for it. The others may be given up.
    bool is_needed = false;
    enum class State : uint8_t { kWaits, kRuns, kDone } state = State::kWaits;
    // How many reads take its bytes from here once it is done.
    size_t readers = 0;
    // Once it is done.
    absl::Status status;
    std::vector<uint8_t> data;
  };

  // It no longer waits, if it did.
  void Forget(const Part &part) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void Run();

  const size_t count_;
  const uint64_t begins_after_;
  // The parts that were read last.
  SharedBlocks kept_;
  absl::Mutex mutex_;
  bool ends_ ABSL_GUARDED_BY(mutex_) = false;
  // The first is made next.
  std::deque<Part *> waiting_ ABSL_GUARDED_BY(mutex_);
  // Something waits, or all is over.
  absl::CondVar has_work_;
  // A part is done.
  absl::CondVar has_part_;
  // They start with the first part that is for them.
  std::vector<bedrock::Thread> threads_ ABSL_GUARDED_BY(mutex_);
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
