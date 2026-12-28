// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a Deflate stream is worth being made again from what it unpacks to,
// and what that takes (DESIGN.md, "Recompression").
#ifndef REFOLD_DEFLATE_UNDO_H_
#define REFOLD_DEFLATE_UNDO_H_

#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/deflate_run.h"
#include "refold/scratch.h"

namespace refold {

struct UndoneDeflate {
  enum class Outcome : uint8_t {
    kWhole,
    // Up to where it is damaged.
    kCut,
    // It stays packed: it has nothing in it, nothing of it can be unpacked, it
    // would unpack to more than Scratch::TakeUnpacked allows, or the record of
    // its packer's choices would be too large.
    kEmpty,
    kDamaged,
    kTooLong,
    kUnpredictable,
  };
  Outcome outcome = Outcome::kEmpty;
  // For DeflatePackWriter. There are none, and all sizes are 0, if it stays
  // packed.
  std::vector<DeflateRun> runs;
  uint64_t unpacked_size = 0;
  uint64_t packed_size = 0;
  uint64_t record_size = 0;
};

// Writes what the stream at the beginning of `packed` unpacks to into
// `contents`, from `offset` on. If it stays packed, something may be written
// there too.
absl::StatusOr<UndoneDeflate> UndoDeflate(
    const Bytes &packed, Scratch &scratch,
    const bedrock::FileDescriptor &contents, uint64_t offset);

}  // namespace refold

#endif  // REFOLD_DEFLATE_UNDO_H_
