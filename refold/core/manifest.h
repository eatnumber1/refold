// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The durable description of a tree of files (DESIGN.md, "The manifest"): each
// name, and all that a file system says of what the name is of. A regular
// file's bytes are an object, of which the manifest has the id.
//
// The form is flat. A name or an inode is found by a few reads, whatever the
// size of the tree, and the same tree always gives the same bytes:
//
//   magic
//   5 numbers    the sizes of the info, the inodes and the names in bytes, and
//                how many inodes and entries there are
//   info         the program that wrote it, and the file systems
//   inode ends   for each inode, a number: where it ends in the inodes
//   inodes       one after another, from inode 1, the root
//   entries      for each entry, three numbers: where its name ends in the
//                names, its inode, and its place in the order in which the file
//                system listed the directory. Those of one directory are
//                together, by name.
//   names        one after another
//   hash         the BLAKE3 of all before it
//
// Not recorded: quotas and locks, which are of users and processes, and whether
// a file system keeps checksums of its own.
#ifndef REFOLD_CORE_MANIFEST_H_
#define REFOLD_CORE_MANIFEST_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"

namespace refold {

struct TimeStamp {
  // Since 1970, and negative before.
  int64_t seconds = 0;
  uint32_t nanoseconds = 0;
  auto operator<=>(const TimeStamp &) const = default;
};

struct Stretch {
  uint64_t offset = 0;
  uint64_t size = 0;
  bool operator==(const Stretch &) const = default;
};

struct Attribute {
  std::string name;
  std::string value;
  bool operator==(const Attribute &) const = default;
};

// What FS_IOC_FSGETXATTR gives, but for the number of extents, which is no
// property of the file.
struct ExtendedFlags {
  uint32_t flags = 0;
  uint32_t extent_size = 0;
  uint32_t project = 0;
  uint32_t copy_extent_size = 0;
  bool operator==(const ExtendedFlags &) const = default;
};

struct Inode {
  // The type and the 12 bits of the mode, as in st_mode.
  uint32_t mode = 0;
  uint32_t owner = 0;
  uint32_t group = 0;
  // What the ids were called when it was recorded; empty if nothing.
  std::string owner_name;
  std::string group_name;
  uint64_t size = 0;
  // Of 512 bytes, as in st_blocks.
  uint64_t blocks = 0;
  // As the file system says. A file may have names outside the tree too, and
  // more in it than links, where a directory is mounted at two places.
  uint64_t links = 0;
  TimeStamp modified;
  TimeStamp accessed;
  TimeStamp changed;
  std::optional<TimeStamp> born;
  // Where it was: the index of its file system in ManifestInfo, and its number.
  uint64_t file_system = 0;
  uint64_t number = 0;
  // Of a device.
  uint32_t major = 0;
  uint32_t minor = 0;
  // What FS_IOC_GETFLAGS gives. Neither if the file system has none.
  std::optional<uint32_t> flags;
  std::optional<ExtendedFlags> extended_flags;
  // By name.
  std::vector<Attribute> attributes;
  // Of a symbolic link.
  std::string target;
  // Of a regular file, which always has it: its bytes. If the store does not
  // keep them, because the file stays where it is, `not_kept` says why.
  std::optional<ObjectId> content;
  std::string not_kept;
  // Of a regular file with holes: where it has data, in ascending order.
  std::optional<std::vector<Stretch>> data;
  // Regular files with the same number, not 0, share extents. The groups are
  // numbered from 1 in the order of their first inodes.
  uint64_t shares = 0;
  // Of a file with fs-verity, what FS_IOC_MEASURE_VERITY gives: the number of
  // the algorithm in decimal, ':' and the digest in hexadecimal.
  std::string verity;

  bool operator==(const Inode &) const = default;
};

struct Entry {
  // Any bytes but '/' and NUL.
  std::string name;
  uint64_t inode = 0;
  // In the order in which the file system listed the directory, from 0.
  uint64_t place = 0;
  bool operator==(const Entry &) const = default;
};

struct FileSystem {
  // As in st_dev, and f_type of statfs(2).
  uint32_t major = 0;
  uint32_t minor = 0;
  uint64_t type = 0;
  // As /proc/self/mountinfo names it, and its options there, such as those for
  // compression. Empty if they were not found.
  std::string name;
  std::string options;
  bool operator==(const FileSystem &) const = default;
};

struct ManifestInfo {
  std::string written_by;
  // In the order of the first inode of each.
  std::vector<FileSystem> file_systems;
  // What could not be looked for, such as attributes that only root sees.
  std::vector<std::string> not_looked_for;
  bool operator==(const ManifestInfo &) const = default;
};

// A whole tree in memory, to be written.
struct Tree {
  struct Node {
    Inode inode;
    // Of a directory, by name.
    std::vector<Entry> entries;
  };
  ManifestInfo info;
  // Inode n is nodes[n - 1]; the root is inode 1. The others have the order in
  // which they are first named by the directories, taken in this same order: so
  // there is one way to write a tree. A directory that is mounted at two places
  // is two of them.
  std::vector<Node> nodes;
};

// kInvalidArgument for a tree that CheckWhole would refuse.
absl::StatusOr<std::string> EncodeManifest(const Tree &tree);

// Any number of threads may use one at once. kDataLoss from any of them for
// what EncodeManifest does not write: never a crash, nor a name that leads out
// of the tree. Only CheckWhole finds a directory that is in itself: whoever
// walks the tree has to call that first.
class Manifest {
 public:
  static constexpr uint64_t kRoot = 1;

  // It reads the beginning alone: whether the rest is whole, CheckWhole says.
  static absl::StatusOr<std::unique_ptr<Manifest>> Open(
      std::unique_ptr<const Bytes> bytes);

  // Reads all of it. kDataLoss unless it is as it was written.
  absl::Status CheckWhole() const;

  const ManifestInfo &info() const { return info_; }
  // They are numbered from 1.
  uint64_t inodes() const { return inodes_; }

  struct Found {
    Inode inode;
    // Of a directory, how many it has. They are numbered from 0.
    uint64_t entries = 0;
    // For GetEntry.
    uint64_t first_entry = 0;
  };
  absl::StatusOr<Found> Get(uint64_t inode) const;
  // The entry `index` of a directory, in the order of names.
  absl::StatusOr<Entry> GetEntry(const Found &directory, uint64_t index) const;
  // The inode of `name` in a directory. nullopt if it has none.
  absl::StatusOr<std::optional<uint64_t>> Find(const Found &directory,
                                               std::string_view name) const;

 private:
  explicit Manifest(std::unique_ptr<const Bytes> bytes)
      : bytes_(std::move(bytes)) {}

  // One of the parts that lie one after another, whose ends are elsewhere.
  struct Parts {
    // Where the number is that says where the first one ends, and how far the
    // next number is.
    uint64_t ends = 0;
    uint64_t step = 0;
    uint64_t begin = 0;
    uint64_t size = 0;
    uint64_t largest = 0;
  };

  absl::StatusOr<std::string> Read(uint64_t offset, uint64_t size) const;
  absl::StatusOr<Stretch> FindPart(const Parts &parts, uint64_t index) const;
  absl::StatusOr<std::string> ReadPart(const Parts &parts,
                                       uint64_t index) const;

  std::unique_ptr<const Bytes> bytes_;
  ManifestInfo info_;
  uint64_t inodes_ = 0;
  uint64_t entries_ = 0;
  Parts inode_parts_;
  Parts name_parts_;
  uint64_t entries_at_ = 0;
  uint64_t hash_at_ = 0;
};

}  // namespace refold

#endif  // REFOLD_CORE_MANIFEST_H_
