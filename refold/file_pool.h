// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Files that are open only while there is room for them, so that an object may
// be made of more files than a process may have open.
#ifndef REFOLD_FILE_POOL_H_
#define REFOLD_FILE_POOL_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"

namespace refold {

// Any number of threads may use one at once.
class FilePool {
 public:
  // At most `open_files` of its files are open, and one more for each read that
  // is going on. The paths are relative to `directory`.
  FilePool(bedrock::FileDescriptor directory, size_t open_files)
      : directory_(std::move(directory)), open_files_(open_files) {}

  // Says after each time that a file was opened whether it is still the right
  // one.
  using Check = std::function<absl::Status()>;

  // The regular file at `path`, as OpenFile gives it. It is opened now, and
  // again for a read after others took its place. kDataLoss from a read if it
  // has another size by then, or the error of `check` if there is one. The pool
  // must outlive what it gives.
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(const std::string &path,
                                                    ReadFrom from,
                                                    Check check = nullptr);

 private:
  class PooledFile;
  struct Place {
    uint64_t number = 0;
    std::unique_ptr<const Bytes> file;
  };
  using Places = std::list<Place>;

  // The open file `number`, which is the caller's until it puts it back, so
  // that nobody closes it meanwhile. Null if it is not here: it was closed, or
  // another read has it.
  std::unique_ptr<const Bytes> Take(uint64_t number);
  // Closes the one that was used least lately if there is no room.
  void PutBack(uint64_t number, std::unique_ptr<const Bytes> file);
  void Forget(uint64_t number);
  Places TakeOut(uint64_t number) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  bedrock::FileDescriptor directory_;
  size_t open_files_;
  absl::Mutex mutex_;
  uint64_t next_number_ ABSL_GUARDED_BY(mutex_) = 0;
  // The one that was used last is the first.
  Places places_ ABSL_GUARDED_BY(mutex_);
  absl::flat_hash_map<uint64_t, Places::iterator> by_number_
      ABSL_GUARDED_BY(mutex_);
};

}  // namespace refold

#endif  // REFOLD_FILE_POOL_H_
