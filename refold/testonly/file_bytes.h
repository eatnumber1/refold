// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_TESTONLY_FILE_BYTES_H_
#define REFOLD_TESTONLY_FILE_BYTES_H_

#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

// What `file`, which must outlive it, holds now. If it gets shorter, a read of
// what is gone is kDataLoss.
absl::StatusOr<std::shared_ptr<const Bytes>> BytesOf(
    const bedrock::FileDescriptor &file);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FILE_BYTES_H_
