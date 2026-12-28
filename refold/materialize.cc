// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/materialize.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/escape.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/compare_trees.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/file_bytes.h"
#include "refold/file_metadata.h"
#include "refold/record.h"
#include "refold/set_flags.h"
#include "refold/share_extents.h"
#include "refold/store.h"
#include "refold/tree_paths.h"

namespace refold {
namespace {

constexpr mode_t kModeBits = 07777;
constexpr mode_t kOursAlone = 0600;
constexpr mode_t kOurDirectory = 0700;

absl::StatusOr<Tree> ReadTree(const Manifest &manifest) {
  RETURN_IF_ERROR(manifest.CheckWhole());
  Tree tree = {.info = manifest.info(), .nodes = {}};
  for (uint64_t i = Manifest::kRoot; i <= manifest.inodes(); ++i) {
    ASSIGN_OR_RETURN(Manifest::Found found, manifest.Get(i));
    std::vector<Entry> entries;
    for (uint64_t j = 0; j < found.entries; ++j) {
      ASSIGN_OR_RETURN(Entry entry, manifest.GetEntry(found, j));
      entries.push_back(std::move(entry));
    }
    tree.nodes.push_back(
        {.inode = std::move(found.inode), .entries = std::move(entries)});
  }
  return tree;
}

// The bytes of a regular file, as many as were recorded. Whether they are those
// of its id, ReadWhole says.
absl::StatusOr<std::unique_ptr<const Bytes>> OpenContent(const Store &store,
                                                         const Inode &inode) {
  if (!inode.not_kept.empty()) {
    return absl::FailedPreconditionError(
        absl::StrCat("The store does not keep them: ", inode.not_kept));
  }
  if (!inode.content.has_value()) {
    return absl::DataLossError("The manifest does not say which they are");
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                   store.Get(*inode.content));
  if (bytes->size() != inode.size) {
    return absl::DataLossError(absl::StrCat("There are ", bytes->size(),
                                            ", and the file is recorded with ",
                                            inode.size));
  }
  return bytes;
}

Difference Lost(std::string path, const absl::Status &why) {
  return {.path = std::move(path),
          .what = absl::StrCat("its bytes cannot be had: ", why.ToString())};
}

absl::Status WriteAll(const bedrock::FileDescriptor &file, uint64_t offset,
                      std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, data.data(), data.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    data = data.subspan(count);
  }
  return absl::OkStatus();
}

// Writes the blocks of a file, in their order, where the map says that there is
// data. A byte that is not 0 is written whatever the map says.
class HoleWriter {
 public:
  HoleWriter(const bedrock::FileDescriptor &file, const Inode &inode)
      : file_(file) {
    if (inode.data.has_value()) {
      data_ = *inode.data;
    } else if (inode.size != 0) {
      data_ = {{.offset = 0, .size = inode.size}};
    }
  }

  absl::Status Write(uint64_t offset, std::span<const uint8_t> block) {
    while (!block.empty()) {
      while (next_ < data_.size() &&
             data_[next_].offset + data_[next_].size <= offset) {
        ++next_;
      }
      bool is_data = next_ < data_.size() && data_[next_].offset <= offset;
      uint64_t end = offset + block.size();
      if (next_ < data_.size()) {
        const Stretch &stretch = data_[next_];
        end = std::min(
            end, is_data ? stretch.offset + stretch.size : stretch.offset);
      }
      std::span<const uint8_t> part =
          block.first(static_cast<size_t>(end - offset));
      if (is_data ||
          absl::c_any_of(part, [](uint8_t byte) { return byte != 0; })) {
        RETURN_IF_ERROR(WriteAll(file_, offset, part));
      }
      offset = end;
      block = block.subspan(part.size());
    }
    return absl::OkStatus();
  }

 private:
  const bedrock::FileDescriptor &file_;
  std::vector<Stretch> data_;
  // The first stretch that ends behind what was written.
  size_t next_ = 0;
};

class Materializer {
 public:
  Materializer(const Store &store, const Tree &tree,
               bedrock::FileDescriptor root)
      : store_(store),
        tree_(tree),
        root_(std::move(root)),
        is_made_(tree.nodes.size()),
        sharer_(tree) {}

  // Reads the tree back and gives it what that must not see or would undo.
  absl::StatusOr<std::vector<Difference>> CompareAndFinish(
      const std::string &path) {
    absl::StatusOr<Tree> copy =
        RecordTree(path, [](const Bytes &content) { return IdOf(content); },
                   {.written_by = "", .outside = "", .from = ReadFrom::kDisk});
    std::vector<Difference> found;
    if (copy.ok()) {
      found = CompareTrees(tree_, *copy);
    } else {
      found.push_back({.path = ".",
                       .what = absl::StrCat("it cannot be read to compare it: ",
                                            copy.status().ToString())});
    }
    for (size_t i = tree_.nodes.size(); i-- > 0;) {
      if (!is_made_[i]) continue;
      const Inode &inode = tree_.nodes[i].inode;
      if (S_ISLNK(inode.mode)) {
        // Reading where it leads was an access.
        ASSIGN_OR_RETURN(bedrock::FileDescriptor file, paths_.Open(root_, i));
        absl::Status status = SetTimes(file, inode);
        if (!status.ok()) {
          LogWhy(status);
          RETURN_IF_ERROR(CompareTimes(i, file, found));
        }
      } else if (!IsReadable(inode)) {
        ASSIGN_OR_RETURN(bedrock::FileDescriptor file, paths_.Open(root_, i));
        ASSIGN_OR_RETURN(mode_t mode, SetMode(file, inode, 0));
        if (mode == (inode.mode & kModeBits)) {
          std::erase(found,
                     Difference{.path = paths_.PathOf(i), .what = "mode"});
        }
      }
    }
    RETURN_IF_ERROR(bedrock::syscalls::syncfs(root_));
    absl::c_move(found, std::back_inserter(differences_));
    return std::move(differences_);
  }

  absl::Status Make() {
    paths_.Add(0, "");
    is_made_[0] = true;
    // Every directory is named by one before it.
    for (size_t i = 0; i < tree_.nodes.size(); ++i) {
      if (S_ISDIR(tree_.nodes[i].inode.mode)) {
        RETURN_IF_ERROR(MakeEntries(i));
      }
    }
    // The last ones first: so a directory is still ours alone, and open to us,
    // while what is in it is reached through it.
    for (size_t i = tree_.nodes.size(); i-- > 0;) {
      if (is_made_[i]) RETURN_IF_ERROR(SetMetadata(i));
    }
    return bedrock::syscalls::syncfs(root_);
  }

 private:
  absl::Status At(const absl::Status &status, size_t directory,
                  std::string_view name) const {
    return absl::Status(status.code(),
                        absl::StrCat(bedrock::EscapeBytes(absl::StrCat(
                                         paths_.PathOf(directory), "/", name)),
                                     ": ", status.message()));
  }

  absl::Status MakeEntries(size_t directory) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor parent,
                     paths_.Open(root_, directory));
    {
      ASSIGN_OR_RETURN(bedrock::FileDescriptor opened, OpenToRead(parent));
      SetFlags(opened, tree_.nodes[directory].inode, WhichFlags::kOfNew);
    }
    // A file has this one until its bytes were checked.
    std::string new_name = "refold-new";
    while (absl::c_any_of(tree_.nodes[directory].entries,
                          // Some file systems have one name for the two.
                          [&](const Entry &entry) {
                            return absl::EqualsIgnoreCase(entry.name, new_name);
                          })) {
      new_name += "_";
    }
    // The first name of an inode is the one that it is numbered by, and is made
    // first: these are in the order of names, as the numbers are.
    for (const Entry &entry : tree_.nodes[directory].entries) {
      size_t node = static_cast<size_t>(entry.inode - 1);
      absl::Status status = absl::OkStatus();
      if (node == made_) {
        paths_.Add(directory, entry.name);
        ++made_;
        status = MakeNode(parent, entry.name, new_name, node);
      } else if (is_made_[node]) {
        status = MakeLink(parent, entry.name, node);
      }
      if (!status.ok()) return At(status, directory, entry.name);
    }
    return absl::OkStatus();
  }

  absl::Status MakeNode(const bedrock::FileDescriptor &parent,
                        const std::string &name, const std::string &new_name,
                        size_t node) {
    const Inode &inode = tree_.nodes[node].inode;
    mode_t type = inode.mode & S_IFMT;
    if (type == S_IFDIR) {
      RETURN_IF_ERROR(bedrock::syscalls::mkdirat(parent, name, kOurDirectory));
    } else if (type == S_IFREG) {
      ASSIGN_OR_RETURN(absl::Status lost, MakeFile(parent, new_name, node));
      if (!lost.ok()) {
        // Its other names are left out with it.
        differences_.push_back(Lost(paths_.PathOf(node), lost));
        return bedrock::syscalls::unlinkat(parent, new_name, 0);
      }
      // Not in place of one that this file system takes for the same name.
      absl::Status other =
          bedrock::syscalls::fstatat(parent, name, AT_SYMLINK_NOFOLLOW)
              .status();
      if (other.ok()) {
        return absl::AlreadyExistsError("There is a file of that name");
      }
      RETURN_IF_ERROR(bedrock::OkIfErrno(other, ENOENT));
      RETURN_IF_ERROR(
          bedrock::syscalls::renameat2(parent, new_name, parent, name, 0));
    } else if (type == S_IFLNK) {
      RETURN_IF_ERROR(bedrock::syscalls::symlinkat(inode.target, parent, name));
    } else {
      absl::Status status = bedrock::syscalls::mknodat(
          parent, name, type | kOursAlone, makedev(inode.major, inode.minor));
      // The comparison finds that it is not there.
      if (bedrock::CarriedErrno(status) == EPERM) return absl::OkStatus();
      RETURN_IF_ERROR(status);
    }
    is_made_[node] = true;
    return absl::OkStatus();
  }

  absl::Status MakeLink(const bedrock::FileDescriptor &parent,
                        const std::string &name, size_t node) const {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor first,
                     paths_.Open(root_, paths_.ParentOf(node)));
    return bedrock::syscalls::linkat(first, paths_.NameOf(node), parent, name,
                                     0);
  }

  // The inner status is why the store does not give the bytes.
  absl::StatusOr<absl::Status> MakeFile(const bedrock::FileDescriptor &parent,
                                        const std::string &name, size_t node) {
    const Inode &inode = tree_.nodes[node].inode;
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(
            parent, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
            kOursAlone));
    SetFlags(file, inode, WhichFlags::kOfNew);
    // The manifest says which files share extents and not where.
    sharer_.Start(file, inode, node);

    absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
        OpenContent(store_, inode);
    if (!bytes.ok()) return bytes.status();
    // First, because a file system may keep space behind the end of a file that
    // grows, and then has data where a hole was.
    RETURN_IF_ERROR(
        bedrock::syscalls::ftruncate(file, static_cast<off_t>(inode.size)));
    HoleWriter writer(file, inode);
    absl::Status written = absl::OkStatus();
    absl::Status content =
        // OpenContent refuses an inode without it.
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        ReadWhole(**bytes, *inode.content,
                  [&](uint64_t offset, std::span<const uint8_t> block) {
                    sharer_.Add(offset, block);
                    written = writer.Write(offset, block);
                    return written;
                  });
    RETURN_IF_ERROR(written);
    if (!content.ok()) return content;
    RETURN_IF_ERROR(sharer_.Share(
        file, [&](size_t other) -> absl::StatusOr<bedrock::FileDescriptor> {
          ASSIGN_OR_RETURN(bedrock::FileDescriptor path,
                           paths_.Open(root_, other));
          return OpenToRead(path);
        }));
    return content;
  }

  // Whether we can read it back with the mode that it had.
  static bool IsReadable(const Inode &inode) {
    mode_t needed = S_ISDIR(inode.mode) ? kOurDirectory : kOursAlone;
    return ::geteuid() == 0 || S_ISLNK(inode.mode) ||
           (inode.mode & needed) == needed;
  }

  // What is not as it was is told of each file, by the comparison. The reason
  // is not, and is often the same for all of them.
  static void LogWhy(const absl::Status &status) {
    if (!status.ok()) {
      LOG_EVERY_N_SEC(WARNING, 60)
          << "A file did not get all of its metadata back: " << status;
    }
  }

  // Returns the mode that the file then has. `more` is added to it.
  static absl::StatusOr<mode_t> SetMode(const bedrock::FileDescriptor &file,
                                        const Inode &inode, mode_t more) {
    ASSIGN_OR_RETURN(struct statx now, StatOf(file));
    mode_t mode = inode.mode & kModeBits;
    // Else a program would run as us that was to run as another.
    if (now.stx_uid != inode.owner) mode &= ~mode_t{S_ISUID | S_ISGID};
    if (now.stx_gid != inode.group) mode &= ~mode_t{S_ISGID};
    LogWhy(bedrock::syscalls::fchmodat(
        bedrock::DirFd::kCwd, bedrock::ProcFdPath(file), mode | more, 0));
    ASSIGN_OR_RETURN(now, StatOf(file));
    return now.stx_mode & kModeBits;
  }

  static absl::Status SetTimes(const bedrock::FileDescriptor &file,
                               const Inode &inode) {
    auto time_of = [](const TimeStamp &time) {
      return timespec{.tv_sec = time.seconds, .tv_nsec = time.nanoseconds};
    };
    const std::array times = {time_of(inode.accessed), time_of(inode.modified)};
    return bedrock::syscalls::utimensat(file, "", times.data(),
                                        AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW);
  }

  // Adds to `found` which times the file does not have, if they are not there.
  absl::Status CompareTimes(size_t node, const bedrock::FileDescriptor &file,
                            std::vector<Difference> &found) const {
    const Inode &inode = tree_.nodes[node].inode;
    ASSIGN_OR_RETURN(struct statx stat, StatOf(file));
    Inode now = InodeOf(stat);
    auto check = [&](bool is_same, std::string_view what) {
      Difference one = {.path = paths_.PathOf(node), .what = std::string(what)};
      if (!is_same && !absl::c_linear_search(found, one)) {
        found.push_back(std::move(one));
      }
    };
    check(now.modified == inode.modified, kModifiedDiffers);
    check(now.accessed == inode.accessed, kAccessedDiffers);
    return absl::OkStatus();
  }

  static void SetOwner(const bedrock::FileDescriptor &file,
                       const Inode &inode) {
    constexpr int kFlags = AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW;
    constexpr uint32_t kAsItIs = std::numeric_limits<uint32_t>::max();
    if (bedrock::syscalls::fchownat(file, "", inode.owner, inode.group, kFlags)
            .ok()) {
      return;
    }
    // We may be in the group and not be the owner.
    LogWhy(bedrock::syscalls::fchownat(file, "", kAsItIs, inode.group, kFlags));
    LogWhy(bedrock::syscalls::fchownat(file, "", inode.owner, kAsItIs, kFlags));
  }

  // Whatever cannot be set, the comparison finds.
  absl::Status SetMetadata(size_t node) const {
    const Inode &inode = tree_.nodes[node].inode;
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file, paths_.Open(root_, node));
    // Open before the mode is set, which may keep us from it.
    std::optional<bedrock::FileDescriptor> opened;
    if (S_ISREG(inode.mode) || S_ISDIR(inode.mode)) {
      ASSIGN_OR_RETURN(opened, OpenToRead(file));
    }

    // This takes away the setuid bit and file capabilities, so it is first.
    SetOwner(file, inode);
    // Before the mode, because a change of the project may take away the setuid
    // bit, and before the attributes, because btrfs has the way in which a file
    // is compressed among them, and changes it with the flags.
    if (opened.has_value()) SetFlags(*opened, inode, WhichFlags::kUnlocked);
    RETURN_IF_ERROR(SetAttributes(file, inode));
    if (!S_ISLNK(inode.mode)) {
      mode_t more = S_ISDIR(inode.mode) ? kOurDirectory : kOursAlone;
      RETURN_IF_ERROR(
          SetMode(file, inode, IsReadable(inode) ? 0 : more).status());
    }
    LogWhy(SetTimes(file, inode));
    if (opened.has_value()) SetFlags(*opened, inode, WhichFlags::kAll);
    return absl::OkStatus();
  }

  static absl::Status SetAttributes(const bedrock::FileDescriptor &file,
                                    const Inode &inode) {
    std::string path = bedrock::ProcFdPath(file);
    // What the file got from the directory or the machine.
    Inode now;
    RETURN_IF_ERROR(ReadAttributes(file, now));
    for (const Attribute &attribute : now.attributes) {
      if (absl::c_none_of(inode.attributes, [&](const Attribute &wanted) {
            return wanted.name == attribute.name;
          })) {
        LogWhy(bedrock::syscalls::removexattr(path, attribute.name));
      }
    }
    for (const Attribute &attribute : inode.attributes) {
      if (absl::c_linear_search(now.attributes, attribute)) continue;
      LogWhy(bedrock::syscalls::setxattr(path, attribute.name,
                                         bedrock::BlobOf(attribute.value), 0));
    }
    return absl::OkStatus();
  }

  const Store &store_;
  const Tree &tree_;
  bedrock::FileDescriptor root_;
  // Of the nodes that have a name so far.
  TreePaths paths_;
  size_t made_ = 1;
  // Not a device that we may not make, nor a file without its bytes.
  std::vector<bool> is_made_;
  ExtentSharer sharer_;
  std::vector<Difference> differences_;
};

absl::StatusOr<bedrock::FileDescriptor> OpenEmpty(const std::string &path) {
  absl::Status made =
      bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, path, kOurDirectory);
  if (bedrock::CarriedErrno(made) != EEXIST) RETURN_IF_ERROR(made);
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   NamesIn(bedrock::DirFd::kCwd, path));
  if (!names.empty()) {
    return absl::FailedPreconditionError(
        "The directory for the tree is not empty");
  }
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                   O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

}  // namespace

absl::StatusOr<MaterializedTree> MaterializeTree(const Store &store,
                                                 const ObjectId &manifest,
                                                 const std::string &path,
                                                 bool dry_run) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, store.Get(manifest));
  ASSIGN_OR_RETURN(std::unique_ptr<Manifest> opened,
                   Manifest::Open(std::move(bytes)));
  ASSIGN_OR_RETURN(Tree tree, ReadTree(*opened));

  MaterializedTree result;
  result.inodes = tree.nodes.size();
  result.not_looked_for = tree.info.not_looked_for;
  TreePaths paths;
  paths.Add(0, "");
  for (size_t i = 0; i < tree.nodes.size(); ++i) {
    const Inode &inode = tree.nodes[i].inode;
    for (const Entry &entry : tree.nodes[i].entries) {
      if (entry.inode > paths.size()) paths.Add(i, entry.name);
    }
    if (!S_ISREG(inode.mode)) continue;
    result.bytes += inode.size;
    if (!dry_run) continue;
    absl::StatusOr<std::unique_ptr<const Bytes>> stored =
        OpenContent(store, inode);
    absl::Status content = stored.status();
    if (content.ok()) {
      content = ReadWhole(
          // OpenContent refuses an inode without it.
          // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
          **stored, *inode.content,
          [](uint64_t, std::span<const uint8_t>) { return absl::OkStatus(); });
    }
    if (!content.ok()) {
      result.differences.push_back(Lost(paths.PathOf(i), content));
    }
  }
  if (dry_run) return result;

  ASSIGN_OR_RETURN(bedrock::FileDescriptor root, OpenEmpty(path));
  Materializer materializer(store, tree, std::move(root));
  RETURN_IF_ERROR(materializer.Make());
  ASSIGN_OR_RETURN(result.differences, materializer.CompareAndFinish(path));
  return result;
}

}  // namespace refold
