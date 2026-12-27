// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/file_metadata.h"

#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/fsverity.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"

namespace refold {
namespace {

// Whether a request failed because the file system does not have it. Some that
// are FUSE's say ENOSYS, and some EINVAL.
bool IsUnknownRequest(const absl::Status &status) {
  constexpr std::array kUnknown = {ENOTTY, EOPNOTSUPP, ENOSYS, EINVAL};
  return absl::c_linear_search(kUnknown, bedrock::CarriedErrno(status));
}

TimeStamp TimeOf(const struct statx_timestamp &time) {
  return {.seconds = time.tv_sec, .nanoseconds = time.tv_nsec};
}

// What a call gives that says how much there is when it gets no room, and
// ERANGE if there is more by the next call.
absl::StatusOr<std::string> ReadGrowing(
    absl::FunctionRef<absl::StatusOr<size_t>(char *, size_t)> read) {
  while (true) {
    ASSIGN_OR_RETURN(size_t size, read(nullptr, 0));
    std::string text(size, '\0');
    if (size == 0) return text;
    absl::StatusOr<size_t> got = read(text.data(), text.size());
    if (bedrock::CarriedErrno(got.status()) == ERANGE) continue;
    RETURN_IF_ERROR(got.status());
    text.resize(*got);
    return text;
  }
}

// Appends `next`, which begins where `data` ends or later, cut off at `size`.
void AppendData(std::vector<Stretch> &data, Stretch next, uint64_t size) {
  if (next.offset >= size) return;
  next.size = std::min(next.size, size - next.offset);
  if (!data.empty() && data.back().offset + data.back().size == next.offset) {
    data.back().size += next.size;
  } else {
    data.push_back(next);
  }
}
void SetData(std::vector<Stretch> data, Inode &inode) {
  bool is_full =
      inode.size == 0 || (data.size() == 1 && data.front().offset == 0 &&
                          data.front().size == inode.size);
  if (!is_full) inode.data = std::move(data);
}

// For a file system without FIEMAP. Others may say that what was allocated, not
// written, and then read is data, as long as it is in the page cache.
absl::Status SeekData(const bedrock::FileDescriptor &file, Inode &inode) {
  std::vector<Stretch> data;
  uint64_t offset = 0;
  while (offset < inode.size) {
    absl::StatusOr<off_t> begin =
        bedrock::syscalls::lseek(file, static_cast<off_t>(offset), SEEK_DATA);
    // There is a hole from here to the end.
    if (bedrock::CarriedErrno(begin.status()) == ENXIO) break;
    RETURN_IF_ERROR(begin.status());
    ASSIGN_OR_RETURN(off_t end,
                     bedrock::syscalls::lseek(file, *begin, SEEK_HOLE));
    uint64_t data_begin = static_cast<uint64_t>(*begin);
    uint64_t data_end = static_cast<uint64_t>(end);
    if (data_begin < offset || data_end <= data_begin) {
      return absl::AbortedError("The file changed while it was read");
    }
    AppendData(data, {.offset = data_begin, .size = data_end - data_begin},
               inode.size);
    offset = data_end;
  }
  SetData(std::move(data), inode);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<struct statx> StatOf(const bedrock::FileDescriptor &file) {
  return bedrock::syscalls::statx(file, "", AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW,
                                  kStatMask);
}

Inode InodeOf(const struct statx &stat) {
  Inode inode;
  inode.mode = stat.stx_mode;
  inode.owner = stat.stx_uid;
  inode.group = stat.stx_gid;
  inode.size = stat.stx_size;
  inode.blocks = stat.stx_blocks;
  inode.links = stat.stx_nlink;
  inode.modified = TimeOf(stat.stx_mtime);
  inode.accessed = TimeOf(stat.stx_atime);
  inode.changed = TimeOf(stat.stx_ctime);
  if ((stat.stx_mask & STATX_BTIME) != 0) inode.born = TimeOf(stat.stx_btime);
  inode.number = stat.stx_ino;
  if (S_ISCHR(stat.stx_mode) || S_ISBLK(stat.stx_mode)) {
    inode.major = stat.stx_rdev_major;
    inode.minor = stat.stx_rdev_minor;
  }
  return inode;
}

bool IsUnchanged(const Inode &recorded, const struct statx &now) {
  Inode inode = InodeOf(now);
  return inode.mode == recorded.mode && inode.owner == recorded.owner &&
         inode.group == recorded.group && inode.size == recorded.size &&
         inode.links == recorded.links && inode.modified == recorded.modified &&
         inode.changed == recorded.changed && inode.born == recorded.born &&
         inode.number == recorded.number && inode.major == recorded.major &&
         inode.minor == recorded.minor;
}

absl::StatusOr<bedrock::FileDescriptor> OpenToRead(
    const bedrock::FileDescriptor &file, int flags) {
  std::string path = bedrock::ProcFdPath(file);
  absl::StatusOr<bedrock::FileDescriptor> opened = bedrock::syscalls::openat(
      bedrock::DirFd::kCwd, path, O_RDONLY | O_NOATIME | O_CLOEXEC | flags);
  if (bedrock::CarriedErrno(opened.status()) != EPERM) return opened;
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                   O_RDONLY | O_CLOEXEC | flags);
}

absl::Status ReadAttributes(const bedrock::FileDescriptor &file, Inode &inode) {
  // A call by path follows it to the file itself, a symbolic link too.
  std::string path = bedrock::ProcFdPath(file);
  absl::StatusOr<std::string> names = ReadGrowing([&](char *list, size_t size) {
    return bedrock::syscalls::listxattr(path, list, size);
  });
  if (bedrock::CarriedErrno(names.status()) == EOPNOTSUPP) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(names.status());
  for (std::string_view name :
       absl::StrSplit(*names, '\0', absl::SkipEmpty())) {
    ASSIGN_OR_RETURN(
        std::string value, ReadGrowing([&](char *bytes, size_t size) {
          return bedrock::syscalls::getxattr(path, name, bytes, size);
        }));
    inode.attributes.push_back(
        {.name = std::string(name), .value = std::move(value)});
  }
  absl::c_sort(inode.attributes, [](const Attribute &a, const Attribute &b) {
    return a.name < b.name;
  });
  return absl::OkStatus();
}

absl::Status ReadTarget(const bedrock::FileDescriptor &file, Inode &inode) {
  // One byte more than Linux lets a target have, to know that it is whole.
  std::string target(PATH_MAX + 1, '\0');
  ASSIGN_OR_RETURN(size_t size, bedrock::syscalls::readlinkat(
                                    file, "", target.data(), target.size()));
  if (size == target.size()) {
    return absl::OutOfRangeError("The target of the link is too long");
  }
  target.resize(size);
  inode.target = std::move(target);
  return absl::OkStatus();
}

absl::Status ReadFlags(const bedrock::FileDescriptor &file, Inode &inode) {
  int flags = 0;
  absl::Status status =
      bedrock::syscalls::ioctl<FS_IOC_GETFLAGS>(file, &flags).status();
  if (status.ok()) {
    inode.flags = static_cast<uint32_t>(flags);
  } else if (!IsUnknownRequest(status)) {
    return status;
  }
  struct fsxattr extended = {};
  status =
      bedrock::syscalls::ioctl<FS_IOC_FSGETXATTR>(file, &extended).status();
  if (status.ok()) {
    inode.extended_flags = {.flags = extended.fsx_xflags,
                            .extent_size = extended.fsx_extsize,
                            .project = extended.fsx_projid,
                            .copy_extent_size = extended.fsx_cowextsize};
  } else if (!IsUnknownRequest(status)) {
    return status;
  }
  return absl::OkStatus();
}

absl::StatusOr<bool> ReadVerity(const bedrock::FileDescriptor &file,
                                const struct statx &stat, Inode &inode) {
  constexpr size_t kLargestDigest = 64;
  constexpr size_t kDigestAt = sizeof(struct fsverity_digest);
  std::array<char, kDigestAt + kLargestDigest> answer{};
  struct fsverity_digest head = {};
  head.digest_size = kLargestDigest;
  bedrock::Store(answer, head);
  absl::Status status =
      bedrock::syscalls::ioctl_named(file, "FS_IOC_MEASURE_VERITY",
                                     FS_IOC_MEASURE_VERITY, answer.data())
          .status();
  // ENODATA: the file has none, though others of the file system may.
  if (bedrock::CarriedErrno(status) == ENODATA) return true;
  if (IsUnknownRequest(status)) {
    // Not the same as none, unless statx knows of fs-verity there.
    return (stat.stx_attributes_mask & STATX_ATTR_VERITY) != 0 &&
           (stat.stx_attributes & STATX_ATTR_VERITY) == 0;
  }
  RETURN_IF_ERROR(status);
  head = bedrock::Load<struct fsverity_digest>(answer);
  if (head.digest_size > kLargestDigest) {
    return absl::DataLossError("The fs-verity digest has a wrong size");
  }
  std::string_view digest = std::string_view(answer.data(), answer.size())
                                .substr(kDigestAt, head.digest_size);
  inode.verity =
      absl::StrCat(head.digest_algorithm, ":", absl::BytesToHexString(digest));
  return true;
}

absl::StatusOr<std::optional<std::vector<Stretch>>> ReadExtents(
    const bedrock::FileDescriptor &file, Inode &inode) {
  // chosen: a file has few extents, and the calls that a larger one takes are
  // cheap beside reading it.
  constexpr uint32_t kExtents = 64;
  std::vector<Stretch> shared;
  std::vector<Stretch> data;
  uint64_t offset = 0;
  while (true) {
    std::array<char,
               sizeof(struct fiemap) + kExtents * sizeof(struct fiemap_extent)>
        answer{};
    auto head = bedrock::Load<struct fiemap>(answer);
    head.fm_start = offset;
    head.fm_length = std::numeric_limits<uint64_t>::max() - offset;
    head.fm_flags = FIEMAP_FLAG_SYNC;
    head.fm_extent_count = kExtents;
    bedrock::Store(answer, head);
    absl::Status status =
        bedrock::syscalls::ioctl_named(file, "FS_IOC_FIEMAP", FS_IOC_FIEMAP,
                                       answer.data())
            .status();
    // EBADR: it does not know the flag.
    if (IsUnknownRequest(status) || bedrock::CarriedErrno(status) == EBADR) {
      RETURN_IF_ERROR(SeekData(file, inode));
      return std::nullopt;
    }
    RETURN_IF_ERROR(status);
    head = bedrock::Load<struct fiemap>(answer);
    std::span<const char> records =
        std::span(answer).subspan(sizeof(struct fiemap));
    bool is_last = head.fm_mapped_extents == 0;
    for (uint32_t i = 0; i < head.fm_mapped_extents; ++i) {
      auto extent = bedrock::Load<struct fiemap_extent>(
          records.subspan(i * sizeof(struct fiemap_extent)));
      is_last = is_last || (extent.fe_flags & FIEMAP_EXTENT_LAST) != 0;
      if ((extent.fe_flags & FIEMAP_EXTENT_SHARED) != 0 &&
          (extent.fe_flags & FIEMAP_EXTENT_UNKNOWN) == 0) {
        bool is_compressed = (extent.fe_flags & FIEMAP_EXTENT_ENCODED) != 0;
        shared.push_back({.offset = extent.fe_physical,
                          .size = is_compressed ? 1 : extent.fe_length});
      }
      uint64_t end = extent.fe_logical + extent.fe_length;
      if (end <= offset) {
        return absl::AbortedError("The file changed while it was read");
      }
      if ((extent.fe_flags & FIEMAP_EXTENT_UNWRITTEN) == 0) {
        uint64_t begin = std::max(uint64_t{extent.fe_logical}, offset);
        AppendData(data, {.offset = begin, .size = end - begin}, inode.size);
      }
      offset = end;
    }
    if (is_last) {
      SetData(std::move(data), inode);
      return shared;
    }
  }
}

}  // namespace refold
