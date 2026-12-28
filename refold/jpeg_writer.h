// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the JPEG pictures in a file, and writes the record that its scans are
// made again from (refold/jpeg_pack.h). Nothing that reads a record uses this,
// so how pictures are found and cut into chunks may change at any time.
//
// No container is read: headers of JPEG are looked for in any place, so a
// photo, its thumbnail, and those in a PDF, a camera's own file or a file that
// is damaged are all found. Each scan is taken as far as it is written again
// just as it was. Whatever is found or not costs only space: the file comes
// back either way.
#ifndef REFOLD_JPEG_WRITER_H_
#define REFOLD_JPEG_WRITER_H_

#include <cstddef>
#include <cstdint>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_pack.h"

namespace refold {

struct JpegPackOptions {
  // The function that makes the file again is JpegPackFunctionOf() this.
  JpegLevel level = JpegLevel::kQuick;
  // A chunk ends with the first row of MCUs after so many bytes of the file, or
  // so many blocks. The last one of a scan may be a third longer. A read makes
  // a whole chunk, and this takes about 3 s with JpegLevel::kSmall. Photos take
  // 0.4% more with a quarter of it, and 0.2% less if they are not cut at all.
  size_t usual_chunk = 750'000;
  size_t usual_blocks = size_t{1} << 17;

  // Whether a chunk with so much ends, and whether the last one of a scan is so
  // short that it becomes part of the one before it.
  bool IsFull(uint64_t bytes, uint64_t blocks) const {
    return bytes >= usual_chunk || blocks >= usual_blocks;
  }
  bool IsShort(uint64_t bytes, uint64_t blocks) const {
    return bytes < usual_chunk / 3 && blocks < usual_blocks / 3;
  }
};

struct JpegPackFacts {
  // The scans of which there is anything in the record.
  uint64_t pictures = 0;
  // How many bytes the part of them has that is in the record, and there.
  uint64_t scan_bytes = 0;
  uint64_t record_bytes = 0;
};

// Writes the two parts of `file` to empty files. Without pictures, what is in
// them is of no use.
absl::StatusOr<JpegPackFacts> WriteJpegPack(
    Computing &computing, const JpegPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &rest, const bedrock::FileDescriptor &record);

}  // namespace refold

#endif  // REFOLD_JPEG_WRITER_H_
