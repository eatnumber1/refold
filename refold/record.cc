// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/record.h"

#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/escape.h"
#include "bedrock/proc_file.h"
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/file_bytes.h"
#include "refold/file_metadata.h"
#include "refold/mounts.h"
#include "refold/shared_extents.h"

namespace refold {
namespace {

// Which file it is: its device and its number there.
using FileKey = std::tuple<uint32_t, uint32_t, uint64_t>;
FileKey KeyOf(const struct statx &stat) {
  return {stat.stx_dev_major, stat.stx_dev_minor, stat.stx_ino};
}

absl::Status Changed() {
  return absl::AbortedError("It changed while the tree was read");
}

// What getpwuid_r or getgrgid_r finds for an id. Empty if it finds nothing.
template <typename Record>
std::string NameOf(uint32_t id,
                   int (*find)(uint32_t, Record *, char *, size_t, Record **),
                   char *Record::*name) {
  std::string buffer(size_t{1} << 10, '\0');
  while (true) {
    Record record = {};
    Record *found = nullptr;
    int error = find(id, &record, buffer.data(), buffer.size(), &found);
    if (error != ERANGE) {
      return found == nullptr ? std::string() : std::string(found->*name);
    }
    buffer.resize(buffer.size() * 2);
  }
}

class Recorder {
 public:
  Recorder(bedrock::FileDescriptor root, KeepBytes keep,
           absl::flat_hash_map<uint64_t, Mount> mounts,
           std::optional<FileKey> outside)
      : root_(std::move(root)),
        keep_(keep),
        mounts_(std::move(mounts)),
        outside_(outside) {}

  absl::StatusOr<Tree> Record(const RecordOptions &options) {
    tree_.info.written_by = options.written_by;
    ASSIGN_OR_RETURN(struct statx stat, StatOf(root_));
    RETURN_IF_ERROR(Add(root_, stat, /*parent=*/0, "").status());
    // Adding the names in a directory adds nodes at the end.
    for (size_t i = 0; i < tree_.nodes.size(); ++i) {
      if (!S_ISDIR(tree_.nodes[i].inode.mode)) continue;
      absl::Status status = RecordDirectory(i);
      if (!status.ok()) return At(std::move(status), PathOf(i));
    }
    std::vector<uint64_t> groups =
        GroupByExtents(std::move(extents_), tree_.nodes.size());
    for (size_t i = 0; i < groups.size(); ++i) {
      tree_.nodes[i].inode.shares = groups[i];
    }
    RETURN_IF_ERROR(NoteWhatIsNotLookedFor());
    return std::move(tree_);
  }

 private:
  // Where a node was first found.
  struct Origin {
    size_t parent = 0;
    std::string name;
    FileKey key;
  };

  // The path below the root of the names from it to the node.
  std::string PathOf(size_t node) const {
    std::vector<std::string_view> names;
    for (; node != 0; node = origins_[node].parent) {
      names.push_back(origins_[node].name);
    }
    std::string path = ".";
    for (; !names.empty(); names.pop_back()) {
      absl::StrAppend(&path, "/", names.back());
    }
    return path;
  }
  // Names the file, once: an error that comes up through its directory has it
  // already.
  absl::Status At(absl::Status status, std::string_view path) {
    if (std::exchange(failure_has_path_, true)) return status;
    return absl::Status(status.code(), absl::StrCat(bedrock::EscapeBytes(path),
                                                    ": ", status.message()));
  }

  // Opens it with O_PATH, by one name after another from the root: a path may
  // be longer than the kernel takes.
  absl::StatusOr<bedrock::FileDescriptor> Open(size_t node) const {
    constexpr int kFlags = O_PATH | O_NOFOLLOW | O_CLOEXEC;
    std::vector<std::string_view> names;
    for (size_t at = node; at != 0; at = origins_[at].parent) {
      names.push_back(origins_[at].name);
    }
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     bedrock::syscalls::openat(root_, ".", kFlags));
    for (; !names.empty(); names.pop_back()) {
      ASSIGN_OR_RETURN(file,
                       bedrock::syscalls::openat(file, names.back(), kFlags));
    }
    ASSIGN_OR_RETURN(struct statx stat, StatOf(file));
    if (KeyOf(stat) != origins_[node].key ||
        !IsUnchanged(tree_.nodes[node].inode, stat)) {
      return Changed();
    }
    return file;
  }

  absl::Status RecordDirectory(size_t node) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor directory, Open(node));
    ASSIGN_OR_RETURN(bedrock::FileDescriptor listing, OpenToRead(directory));
    {
      Inode &inode = tree_.nodes[node].inode;
      RETURN_IF_ERROR(ReadAttributes(directory, inode));
      RETURN_IF_ERROR(ReadFlags(listing, inode));
    }
    ASSIGN_OR_RETURN(std::vector<std::string> names, NamesIn(listing));
    std::vector<Entry> entries;
    entries.reserve(names.size());
    for (std::string &name : names) {
      entries.push_back({.name = std::move(name), .place = entries.size()});
    }
    absl::c_sort(entries, [](const Entry &a, const Entry &b) {
      return a.name < b.name;
    });
    for (Entry &entry : entries) {
      absl::StatusOr<uint64_t> inode = Find(directory, node, entry.name);
      if (!inode.ok()) {
        return At(inode.status(), absl::StrCat(PathOf(node), "/", entry.name));
      }
      entry.inode = *inode;
    }
    tree_.nodes[node].entries = std::move(entries);
    ASSIGN_OR_RETURN(struct statx after, StatOf(directory));
    if (!IsUnchanged(tree_.nodes[node].inode, after)) return Changed();
    return absl::OkStatus();
  }

  // The number of the inode that `name` is of, which is a new one unless it is
  // a file that had another name before.
  absl::StatusOr<uint64_t> Find(const bedrock::FileDescriptor &directory,
                                size_t parent, const std::string &name) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     bedrock::syscalls::openat(
                         directory, name, O_PATH | O_NOFOLLOW | O_CLOEXEC));
    ASSIGN_OR_RETURN(struct statx stat, StatOf(file));
    if (!S_ISDIR(stat.stx_mode)) {
      auto found = files_.find(KeyOf(stat));
      if (found != files_.end()) {
        if (!IsUnchanged(tree_.nodes[found->second].inode, stat)) {
          return Changed();
        }
        return found->second + 1;
      }
    }
    return Add(file, stat, parent, name);
  }

  // The number of a new inode, with all but what RecordDirectory adds.
  absl::StatusOr<uint64_t> Add(const bedrock::FileDescriptor &file,
                               const struct statx &stat, size_t parent,
                               const std::string &name) {
    FileKey key = KeyOf(stat);
    if (key == outside_) {
      return absl::InvalidArgumentError(
          "It is the store, which cannot be in the tree");
    }
    size_t node = tree_.nodes.size();
    Inode inode = InodeOf(stat);
    inode.file_system = FileSystemOf(stat);
    inode.owner_name = OwnerName(inode.owner);
    inode.group_name = GroupName(inode.group);
    if (!S_ISDIR(inode.mode)) {
      RETURN_IF_ERROR(ReadAttributes(file, inode));
      if (S_ISREG(inode.mode)) {
        RETURN_IF_ERROR(ReadRegular(file, stat, node, inode));
      } else if (S_ISLNK(inode.mode)) {
        RETURN_IF_ERROR(ReadTarget(file, inode));
      }
      ASSIGN_OR_RETURN(struct statx after, StatOf(file));
      if (!IsUnchanged(inode, after)) return Changed();
      // What was written just before has a place on the disk only now.
      inode.blocks = after.stx_blocks;
      files_.emplace(key, node);
      has_special_ = has_special_ || !S_ISREG(inode.mode);
    }
    tree_.nodes.push_back({.inode = std::move(inode), .entries = {}});
    origins_.push_back({.parent = parent, .name = name, .key = key});
    return node + 1;
  }

  absl::Status ReadRegular(const bedrock::FileDescriptor &file,
                           const struct statx &stat, size_t node,
                           Inode &inode) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor opened, OpenToRead(file));
    RETURN_IF_ERROR(ReadFlags(opened, inode));
    RETURN_IF_ERROR(ReadVerity(opened, inode));
    ASSIGN_OR_RETURN(std::vector<Stretch> shared, ReadSharedExtents(opened));
    uint64_t disk = DiskOf(stat);
    for (const Stretch &extent : shared) {
      extents_.push_back({.disk = disk,
                          .offset = extent.offset,
                          .size = extent.size,
                          .file = node});
    }
    RETURN_IF_ERROR(ReadHoles(opened, inode));
    // A file of /proc says that it has no bytes, and has some.
    char more = '\0';
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pread(opened, &more, 1,
                                              static_cast<off_t>(inode.size)));
    if (count != 0) {
      return absl::DataLossError("It has more bytes than its size says");
    }
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     BytesOfFile(std::move(opened)));
    if (bytes->size() != inode.size) return Changed();
    ASSIGN_OR_RETURN(inode.content, keep_(*bytes));
    return absl::OkStatus();
  }

  // One number for all that is on the same file system, which may have several
  // device numbers.
  uint64_t DiskOf(const struct statx &stat) const {
    auto mount = mounts_.find(stat.stx_mnt_id);
    bool is_known = mount != mounts_.end();
    uint32_t major = is_known ? mount->second.major : stat.stx_dev_major;
    uint32_t minor = is_known ? mount->second.minor : stat.stx_dev_minor;
    constexpr int kMinorBits = 32;
    return (uint64_t{major} << kMinorBits) | minor;
  }

  uint64_t FileSystemOf(const struct statx &stat) {
    std::vector<FileSystem> &all = tree_.info.file_systems;
    auto found = absl::c_find_if(all, [&](const FileSystem &one) {
      return one.major == stat.stx_dev_major && one.minor == stat.stx_dev_minor;
    });
    if (found == all.end()) {
      FileSystem next;
      next.major = stat.stx_dev_major;
      next.minor = stat.stx_dev_minor;
      auto mount = mounts_.find(stat.stx_mnt_id);
      if (mount != mounts_.end()) {
        next.name = mount->second.type;
        next.options = mount->second.options;
      }
      found = all.insert(found, std::move(next));
    }
    return static_cast<uint64_t>(found - all.begin());
  }

  const std::string &OwnerName(uint32_t id) {
    auto [found, is_new] = owners_.try_emplace(id);
    if (is_new) found->second = NameOf(id, &::getpwuid_r, &passwd::pw_name);
    return found->second;
  }
  const std::string &GroupName(uint32_t id) {
    auto [found, is_new] = groups_.try_emplace(id);
    if (is_new) found->second = NameOf(id, &::getgrgid_r, &group::gr_name);
    return found->second;
  }

  absl::Status NoteWhatIsNotLookedFor() {
    std::vector<std::string> &notes = tree_.info.not_looked_for;
    ASSIGN_OR_RETURN(std::string text,
                     bedrock::ReadProcFile("/proc/self/status"));
    ASSIGN_OR_RETURN(bedrock::ProcCredentials credentials,
                     bedrock::ParseProcStatus(text));
    ASSIGN_OR_RETURN(bool is_init, bedrock::InInitUserNamespace());
    if (!is_init || !credentials.cap_effective.Has(CAP_SYS_ADMIN)) {
      notes.emplace_back(
          "trusted.* attributes: Linux hides them from all but root");
    }
    if (has_special_) {
      notes.emplace_back(
          "the inode flags of symbolic links, FIFOs, sockets and devices");
    }
    return absl::OkStatus();
  }

  bedrock::FileDescriptor root_;
  KeepBytes keep_;
  absl::flat_hash_map<uint64_t, Mount> mounts_;
  std::optional<FileKey> outside_;

  Tree tree_;
  // Of each node.
  std::vector<Origin> origins_;
  // The nodes that are no directories.
  absl::flat_hash_map<FileKey, size_t> files_;
  std::vector<SharedExtent> extents_;
  absl::flat_hash_map<uint32_t, std::string> owners_;
  absl::flat_hash_map<uint32_t, std::string> groups_;
  bool has_special_ = false;
  bool failure_has_path_ = false;
};

}  // namespace

absl::StatusOr<Tree> RecordTree(const std::string &path, KeepBytes keep,
                                const RecordOptions &options) {
  constexpr int kFlags = O_PATH | O_DIRECTORY | O_CLOEXEC;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor root,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, path, kFlags));
  std::optional<FileKey> outside;
  if (!options.outside.empty()) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor directory,
                     bedrock::syscalls::openat(bedrock::DirFd::kCwd,
                                               options.outside, kFlags));
    ASSIGN_OR_RETURN(struct statx stat, StatOf(directory));
    outside = KeyOf(stat);
  }
  ASSIGN_OR_RETURN(std::string mountinfo, bedrock::ReadMountinfo());
  // A file system that is mounted from here on is recorded without its name.
  ASSIGN_OR_RETURN(auto mounts, ParseMountinfo(mountinfo));
  return Recorder(std::move(root), keep, std::move(mounts), outside)
      .Record(options);
}

}  // namespace refold
