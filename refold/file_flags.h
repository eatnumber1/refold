// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The inode flags that a program can set.
#ifndef REFOLD_FILE_FLAGS_H_
#define REFOLD_FILE_FLAGS_H_

#include <linux/fs.h>

#include <array>
#include <cstdint>
#include <string_view>

namespace refold {

struct FlagName {
  uint32_t flag = 0;
  std::string_view name;
};

// Of FS_IOC_SETFLAGS, with what chattr(1) calls them. Those that lock a file,
// so that it can no longer be changed, are last, and the one that locks the
// flags too is the very last.
inline constexpr std::array kSettableFlags = {
    FlagName{FS_SECRM_FL, "secure deletion"},
    FlagName{FS_UNRM_FL, "undeletable"},
    FlagName{FS_COMPR_FL, "compressed"},
    FlagName{FS_SYNC_FL, "synchronous updates"},
    FlagName{FS_NODUMP_FL, "no dump"},
    FlagName{FS_NOATIME_FL, "no atime updates"},
    FlagName{FS_NOCOMP_FL, "don't compress"},
    FlagName{FS_JOURNAL_DATA_FL, "data journaling"},
    FlagName{FS_NOTAIL_FL, "no tail-merging"},
    FlagName{FS_DIRSYNC_FL, "synchronous directory updates"},
    FlagName{FS_TOPDIR_FL, "top of directory hierarchy"},
    FlagName{FS_NOCOW_FL, "no copy on write"},
    FlagName{FS_DAX_FL, "direct access"},
    FlagName{FS_PROJINHERIT_FL, "project hierarchy"},
    FlagName{FS_CASEFOLD_FL, "casefold"},
    FlagName{FS_APPEND_FL, "append only"},
    FlagName{FS_IMMUTABLE_FL, "immutable"},
};
inline constexpr uint32_t kLockingFlags = FS_APPEND_FL | FS_IMMUTABLE_FL;
// Of the first ones, those that take effect only on a file without bytes or a
// directory without entries.
inline constexpr uint32_t kFlagsOfNew = FS_COMPR_FL | FS_NOCOMP_FL |
                                        FS_NOCOW_FL | FS_DAX_FL |
                                        FS_JOURNAL_DATA_FL | FS_CASEFOLD_FL;

// Of FS_IOC_FSSETXATTR, but for those that are among the ones above too.
inline constexpr std::array kSettableExtendedFlags = {
    FlagName{FS_XFLAG_REALTIME, "realtime"},
    FlagName{FS_XFLAG_RTINHERIT, "realtime inheritance"},
    FlagName{FS_XFLAG_NOSYMLINKS, "no symbolic links"},
    FlagName{FS_XFLAG_EXTSIZE, "extent size"},
    FlagName{FS_XFLAG_EXTSZINHERIT, "extent size inheritance"},
    FlagName{FS_XFLAG_NODEFRAG, "no defragmentation"},
    FlagName{FS_XFLAG_FILESTREAM, "filestream"},
    FlagName{FS_XFLAG_COWEXTSIZE, "copy extent size"},
};
inline constexpr uint32_t kExtendedFlagsOfNew =
    FS_XFLAG_REALTIME | FS_XFLAG_EXTSIZE | FS_XFLAG_COWEXTSIZE;

}  // namespace refold

#endif  // REFOLD_FILE_FLAGS_H_
