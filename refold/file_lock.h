// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One writer at a time. bedrock has no flock(2).
#ifndef REFOLD_FILE_LOCK_H_
#define REFOLD_FILE_LOCK_H_

#include "absl/status/status.h"
#include "bedrock/syscalls.h"

namespace refold {

// Until the file is closed, by a crash too. kFailedPrecondition if another
// process has it.
absl::Status LockWhole(const bedrock::FileDescriptor &file);

}  // namespace refold

#endif  // REFOLD_FILE_LOCK_H_
