// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file system says of one file (DESIGN.md, section 5.1).
#ifndef REFOLD_FILE_METADATA_H_
#define REFOLD_FILE_METADATA_H_

#include <sys/stat.h>

#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"

namespace refold {

// Of what `file` refers to, which may be open with O_PATH.
absl::StatusOr<struct statx> StatOf(const bedrock::FileDescriptor &file);

// What `stat` says. What it does not is left out: names, contents and all that
// ReadMetadata adds.
Inode InodeOf(const struct statx &stat);

// Whether `now` is still what was recorded, but for the time of the last
// access, which reading may change, and the allocated size, which changes when
// what was written goes to the disk.
bool IsUnchanged(const Inode &recorded, const struct statx &now);

// The regular file or directory that `file`, open with O_PATH, refers to, open
// for reading. Reading it does not change when it was accessed, unless it is
// somebody else's and we are not root.
absl::StatusOr<bedrock::FileDescriptor> OpenToRead(
    const bedrock::FileDescriptor &file);

// Adds to InodeOf what takes other calls. `file` is open with O_PATH.
absl::Status ReadAttributes(const bedrock::FileDescriptor &file, Inode &inode);
absl::Status ReadTarget(const bedrock::FileDescriptor &file, Inode &inode);
// `file` is open for reading. Neither, for a file system that has none.
absl::Status ReadFlags(const bedrock::FileDescriptor &file, Inode &inode);
// Where a regular file has data, and its fs-verity digest.
absl::Status ReadHoles(const bedrock::FileDescriptor &file, Inode &inode);
absl::Status ReadVerity(const bedrock::FileDescriptor &file, Inode &inode);

// Where on its disk a regular file has the extents that it shares, with any
// file or with itself. What was written lately is written out first. None for
// a file system that does not say.
absl::StatusOr<std::vector<Stretch>> ReadSharedExtents(
    const bedrock::FileDescriptor &file);

}  // namespace refold

#endif  // REFOLD_FILE_METADATA_H_
