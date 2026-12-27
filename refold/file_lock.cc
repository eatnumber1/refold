// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_lock.h"

#include <sys/file.h>

#include <cerrno>

#include "absl/status/status.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

absl::Status LockWhole(const bedrock::FileDescriptor &file) {
  if (flock(bedrock::FdAccess::Get(file), LOCK_EX | LOCK_NB) == 0) {
    return absl::OkStatus();
  }
  if (errno == EWOULDBLOCK) {
    return absl::FailedPreconditionError("Another run is writing the file");
  }
  return bedrock::ErrnoToStatus(errno, "flock");
}

}  // namespace refold
