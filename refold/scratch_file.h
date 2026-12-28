// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One file for all that is made on the way to a plan.
#ifndef REFOLD_SCRATCH_FILE_H_
#define REFOLD_SCRATCH_FILE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/opened_objects.h"

namespace refold {

// It has no name, and any number of things in it take one descriptor. It is for
// one thread.
class ScratchFile {
 public:
  static absl::StatusOr<std::unique_ptr<ScratchFile>> Make(
      std::string directory);

  // What `write` makes in the empty file that it gets. It stays as long as
  // this.
  absl::StatusOr<const Bytes *absl_nonnull> Add(
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write);
  // The same bytes, for as long as this.
  absl::StatusOr<const Bytes *absl_nonnull> AddCopy(const Bytes &bytes);

 private:
  ScratchFile(std::string directory, bedrock::FileDescriptor file)
      : directory_(std::move(directory)), file_(std::move(file)) {}

  const std::string directory_;
  bedrock::FileDescriptor file_;
  uint64_t size_ = 0;
  // They read the file.
  OpenedObjects added_;
};

}  // namespace refold

#endif  // REFOLD_SCRATCH_FILE_H_
