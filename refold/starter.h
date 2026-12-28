// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A process that does nothing but start others. A process that is forked has
// any lock that another thread held then, for good. This one never has a second
// thread, so what it starts is sound, whatever threads the first process has.
#ifndef REFOLD_STARTER_H_
#define REFOLD_STARTER_H_

#include <sys/types.h>

#include <functional>
#include <memory>

#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/fd.h"

namespace refold {

class Starter {
 public:
  // What each of the new processes does. It has nothing open but its end of a
  // connection, and /dev/null as standard output and error.
  using Body = std::function<void(bedrock::FileDescriptor socket)>;
  // Not while another thread runs.
  static absl::StatusOr<std::unique_ptr<Starter>> Start(const Body &body);
  // The process ends, and all that it started. They also end if this process
  // does so in any other way.
  ~Starter();
  Starter(const Starter &) = delete;
  Starter &operator=(const Starter &) = delete;

  struct Process {
    pid_t number = 0;
    // This process's end of the connection. The other end is closed once the
    // other process has gone.
    bedrock::FileDescriptor socket;
  };
  absl::StatusOr<Process> StartProcess();
  // Ends one that it started, and returns how that one ended (waitpid(2)), or 0
  // if that is not known. Once for each, as its number may be another's then.
  int End(pid_t number);

 private:
  Starter(pid_t process, bedrock::FileDescriptor socket);

  // The process that starts others hears the end of the connection, and ends.
  void Close() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  const pid_t process_;
  // A question and its answer are not mixed with others.
  absl::Mutex mutex_;
  const bedrock::FileDescriptor socket_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace refold

#endif  // REFOLD_STARTER_H_
