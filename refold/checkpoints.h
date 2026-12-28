// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Places inside a long stream from which it can be decoded without what lies
// before (DESIGN.md, "Sparse checkpoints for long streams"), so that a read
// costs the same however long the stream is.
#ifndef REFOLD_CHECKPOINTS_H_
#define REFOLD_CHECKPOINTS_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {

// How far apart checkpoints are.
struct CheckpointSpacing {
  // The most that a stretch between two of them may make.
  uint64_t bytes = uint64_t{1} << 27;
  // About how long a processor core may take for one, by the estimate that
  // WriteCheckpoints is given. A decoder that forgets now and then
  // (ByteSource::Forgets) may take a few times as long, as its checkpoints are
  // else larger than what they save.
  double seconds = 4;
};

// An estimate of how long the first `bytes` bytes of a stream took to decode,
// which are those that were just read.
using SecondsTo = absl::FunctionRef<double(uint64_t bytes)>;

// Reads the first `size` bytes of `source`, from which nothing was read, and
// writes checkpoints to the empty file `out`: one after another, and then a
// table of where they are. Returns the sizes of these parts. A read through a
// checkpoint needs its part and a few numbers of the table. `source` needs
// ByteSource::Save, and `spacing.bytes` is not 0.
absl::StatusOr<std::vector<uint64_t>> WriteCheckpoints(
    ByteSource &source, uint64_t size, const CheckpointSpacing &spacing,
    SecondsTo seconds, const bedrock::FileDescriptor &out);

// Opens the stream at its front. Threads may call it at the same time.
using StreamOpener =
    absl::AnyInvocable<absl::StatusOr<std::unique_ptr<ByteSource>>() const>;

// The first `size` bytes of what `open` gives. `checkpoints` is what
// WriteCheckpoints wrote of the same stream and size, and must outlive this. A
// read decodes at most a stretch between two checkpoints more than it returns
// at each of its ends. The stretches that were read last are kept in files
// without a name in `directory` (refold/spool.h). Checkpoints that are damaged
// make a read fail or give wrong bytes.
absl::StatusOr<std::unique_ptr<const Bytes>> OpenWithCheckpoints(
    std::string directory, StreamOpener open, const Bytes &checkpoints,
    uint64_t size);

}  // namespace refold

#endif  // REFOLD_CHECKPOINTS_H_
