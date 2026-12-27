// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/set_flags.h"

#include <linux/fs.h>
#include <sys/ioctl.h>

#include <cstdint>

#include "bedrock/ioctl_requests.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"
#include "refold/file_flags.h"

namespace refold {
namespace {

// `now` with the bits of `mask` as in `wanted`.
constexpr uint32_t Mix(uint32_t now, uint32_t wanted, uint32_t mask) {
  return (now & ~mask) | (wanted & mask);
}

// Whether the file has them now.
bool TryFlags(const bedrock::FileDescriptor &file, uint32_t wanted,
              uint32_t mask) {
  int flags = 0;
  if (!bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags).ok()) {
    return false;
  }
  uint32_t now = static_cast<uint32_t>(flags);
  if (Mix(now, wanted, mask) == now) return true;
  flags = static_cast<int>(Mix(now, wanted, mask));
  return bedrock::syscalls::ioctl<FS_IOC_SETFLAGS>(file, &flags).ok();
}

struct ExtendedMask {
  uint32_t flags = 0;
  bool extent_size = false;
  bool project = false;
  bool copy_extent_size = false;
};
bool TryExtended(const bedrock::FileDescriptor &file,
                 const ExtendedFlags &wanted, const ExtendedMask &mask) {
  struct fsxattr now = {};
  if (!bedrock::syscalls::ioctl<FS_IOC_FSGETXATTR>(file, &now).ok()) {
    return false;
  }
  struct fsxattr next = now;
  next.fsx_xflags = Mix(now.fsx_xflags, wanted.flags, mask.flags);
  if (mask.extent_size) next.fsx_extsize = wanted.extent_size;
  if (mask.project) next.fsx_projid = wanted.project;
  if (mask.copy_extent_size) next.fsx_cowextsize = wanted.copy_extent_size;
  if (next.fsx_xflags == now.fsx_xflags &&
      next.fsx_extsize == now.fsx_extsize &&
      next.fsx_projid == now.fsx_projid &&
      next.fsx_cowextsize == now.fsx_cowextsize) {
    return true;
  }
  return bedrock::syscalls::ioctl<FS_IOC_FSSETXATTR>(file, &next).ok();
}

void SetExtended(const bedrock::FileDescriptor &file,
                 const ExtendedFlags &wanted, WhichFlags which) {
  bool all = which != WhichFlags::kOfNew;
  ExtendedMask mask = {.flags = 0,
                       .extent_size = true,
                       .project = all,
                       .copy_extent_size = true};
  for (const FlagName &one : kSettableExtendedFlags) {
    if (all || (one.flag & kExtendedFlagsOfNew) != 0) mask.flags |= one.flag;
  }
  if (TryExtended(file, wanted, mask)) return;
  // A call sets all or none. A size goes with the flags that turn it on.
  constexpr uint32_t kOfSize = FS_XFLAG_EXTSIZE | FS_XFLAG_EXTSZINHERIT;
  TryExtended(file, wanted,
              {.flags = mask.flags & kOfSize, .extent_size = true});
  TryExtended(
      file, wanted,
      {.flags = mask.flags & FS_XFLAG_COWEXTSIZE, .copy_extent_size = true});
  TryExtended(file, wanted, {.project = mask.project});
  for (const FlagName &one : kSettableExtendedFlags) {
    TryExtended(file, wanted,
                {.flags = one.flag & mask.flags &
                          ~(kOfSize | uint32_t{FS_XFLAG_COWEXTSIZE})});
  }
}

}  // namespace

void SetFlags(const bedrock::FileDescriptor &file, const Inode &inode,
              WhichFlags which) {
  // Before the flags that lock the file.
  if (inode.extended_flags.has_value()) {
    SetExtended(file, *inode.extended_flags, which);
  }
  if (!inode.flags.has_value()) return;
  uint32_t mask = 0;
  for (const FlagName &one : kSettableFlags) mask |= one.flag;
  if (which == WhichFlags::kOfNew) mask = kFlagsOfNew;
  if (which == WhichFlags::kUnlocked) mask &= ~kLockingFlags;
  if (TryFlags(file, *inode.flags, mask)) return;
  // One that the file system does not have must not cost the others.
  for (const FlagName &one : kSettableFlags) {
    if ((one.flag & mask) != 0) TryFlags(file, *inode.flags, one.flag);
  }
}

}  // namespace refold
