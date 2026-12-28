// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds Deflate streams in any file: gzip members, zlib streams, as in PDF and
// in the data of many programs, and the pictures of PNG files (DESIGN.md,
// "Recompression").
#ifndef REFOLD_DEFLATE_FIND_H_
#define REFOLD_DEFLATE_FIND_H_

#include <cstdint>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct DeflateStretch {
  uint64_t offset = 0;
  uint64_t size = 0;
};

struct FoundDeflate {
  // Where the stream lies, without its header and its checksum. PNG has it in
  // pieces.
  std::vector<DeflateStretch> stretches;
  bool is_gzip = false;
};

// The streams, in the order in which they begin. None lies in another. Each has
// the checksum of what it unpacks to behind it, or is cut or damaged after so
// many bytes that they can be nothing else. A GCZ image is said to have none.
// One that unpacks to more than `most_unpacked` bytes is none either. Once the
// search has done far too much for nothing, as only a file made for that has it
// do, no more are looked for.
absl::StatusOr<std::vector<FoundDeflate>> FindDeflate(
    const std::shared_ptr<const Bytes> &bytes, uint64_t most_unpacked);

}  // namespace refold

#endif  // REFOLD_DEFLATE_FIND_H_
