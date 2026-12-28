// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the JPEG pictures with several scans in a file, and writes the file in
// which each has one, and the record of how they had several
// (refold/jpeg_scans.h). Nothing that reads a record uses this, so how pictures
// are found and cut into chunks may change at any time.
//
// As in refold/jpeg_writer.h, pictures are found in any file, and each is taken
// as far as it is written again just as it was.
#ifndef REFOLD_JPEG_SCANS_WRITER_H_
#define REFOLD_JPEG_SCANS_WRITER_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_writer.h"

namespace refold {

struct JpegScansOptions {
  // How the one scan will be cut into chunks. Those of the scans are cut at the
  // same rows, so that each takes one of them.
  JpegPackOptions pack;
  // A picture whose scans have fewer bytes is left. What the one scan and the
  // record have beside the numbers is some 600 bytes.
  uint64_t least_scan_bytes = 4096;
};

struct JpegScansFacts {
  // How many pictures have one scan now, and how many bytes their scans had.
  uint64_t pictures = 0;
  uint64_t scan_bytes = 0;
  // Chunks that did not come out again, and are left as they were. There are
  // none, unless something here is wrong.
  uint64_t failed_chunks = 0;
};

// Writes the two parts of `file` to empty files. Without pictures, what is in
// them is of no use.
absl::StatusOr<JpegScansFacts> WriteJpegScans(
    const JpegScansOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &rest, const bedrock::FileDescriptor &record);

}  // namespace refold

#endif  // REFOLD_JPEG_SCANS_WRITER_H_
