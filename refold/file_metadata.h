// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file system says of one file (DESIGN.md, section 5.1).
#ifndef REFOLD_FILE_METADATA_H_
#define REFOLD_FILE_METADATA_H_

#include <sys/stat.h>

#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"

namespace refold {

// What InodeOf and IsUnchanged need.
inline constexpr unsigned int kStatMask =
    STATX_BASIC_STATS | STATX_BTIME | STATX_MNT_ID;
// Of what `file` refers to, which may be open with O_PATH.
absl::StatusOr<struct statx> StatOf(const bedrock::FileDescriptor &file);

// What `stat` says. What it does not is left out: names, contents and all that
// the functions below read.
Inode InodeOf(const struct statx &stat);

// Whether `now` is still what was recorded, but for the time of the last
// access, which reading may change, and the allocated size, which changes when
// what was written goes to the disk.
bool IsUnchanged(const Inode &recorded, const struct statx &now);

// The regular file or directory that `file`, open with O_PATH, refers to, open
// for reading. Reading it does not change when it was accessed, unless it is
// somebody else's and we are not root. `flags` are more of those of open(2).
absl::StatusOr<bedrock::FileDescriptor> OpenToRead(
    const bedrock::FileDescriptor &file, int flags = 0);

// Adds to InodeOf what takes other calls. `file` is open with O_PATH.
absl::Status ReadAttributes(const bedrock::FileDescriptor &file, Inode &inode);
absl::Status ReadTarget(const bedrock::FileDescriptor &file, Inode &inode);
// `file` is open for reading. Neither, for a file system that has none.
absl::Status ReadFlags(const bedrock::FileDescriptor &file, Inode &inode);
// The fs-verity digest of a regular file. False if the file system does not say
// whether there is one.
absl::StatusOr<bool> ReadVerity(const bedrock::FileDescriptor &file,
                                const struct statx &stat, Inode &inode);

// Sets where a regular file has data, and returns where on its disk it has the
// extents that it shares, with any file or with itself: nullopt if the file
// system does not say. Of an extent that is compressed on the disk only the
// first byte is given, because its size there is not known. What was written
// lately is written out first. Space that was allocated and never written is a
// hole.
absl::StatusOr<std::optional<std::vector<Stretch>>> ReadExtents(
    const bedrock::FileDescriptor &file, Inode &inode);

}  // namespace refold

#endif  // REFOLD_FILE_METADATA_H_
