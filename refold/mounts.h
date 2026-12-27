// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mounts that /proc/self/mountinfo lists.
#ifndef REFOLD_MOUNTS_H_
#define REFOLD_MOUNTS_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace refold {

struct Mount {
  // Of the whole file system. The st_dev of a file may be another one: each
  // subvolume of a btrfs has its own.
  uint32_t major = 0;
  uint32_t minor = 0;
  // Such as "btrfs", and all its options with commas between: those of the
  // mount, and then those of the file system. As the kernel escapes them.
  std::string type;
  std::string options;
};

// By the mount's id, which is statx's stx_mnt_id. kInvalidArgument for a line
// that proc_pid_mountinfo(5) does not describe.
absl::StatusOr<absl::flat_hash_map<uint64_t, Mount>> ParseMountinfo(
    std::string_view mountinfo);

}  // namespace refold

#endif  // REFOLD_MOUNTS_H_
