// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/compare_trees.h"

#include <linux/fs.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "refold/core/manifest.h"
#include "refold/file_flags.h"

namespace refold {
namespace {

class Comparer {
 public:
  Comparer(const Tree &original, const Tree &copy)
      : original_(original),
        copy_(copy),
        copy_of_(original.nodes.size()),
        original_of_(copy.nodes.size()) {}

  std::vector<Difference> Compare() {
    Pair(0, 0, ".");
    while (!directories_.empty()) {
      Directory next = std::move(directories_.front());
      directories_.pop_front();
      CompareEntries(next);
    }
    return std::move(differences_);
  }

 private:
  struct Directory {
    size_t original = 0;
    size_t copy = 0;
    std::string path;
  };

  void Add(std::string_view path, std::string_view what) {
    differences_.push_back(
        {.path = std::string(path), .what = std::string(what)});
  }

  // For one name, what it is of in both.
  void Pair(size_t original, size_t copy, const std::string &path) {
    bool is_first = !copy_of_[original].has_value();
    // One file in one tree is two in the other.
    if (copy_of_[original].value_or(copy) != copy ||
        original_of_[copy].value_or(original) != original) {
      Add(path, "not the same file as under its other names");
    }
    if (!is_first) return;
    copy_of_[original] = copy;
    original_of_[copy] = original;
    const Inode &a = original_.nodes[original].inode;
    const Inode &b = copy_.nodes[copy].inode;
    if ((a.mode & S_IFMT) != (b.mode & S_IFMT)) {
      Add(path, "type");
      return;
    }
    CompareInodes(a, b, path);
    if (S_ISDIR(a.mode)) {
      directories_.push_back(
          {.original = original, .copy = copy, .path = path});
    }
  }

  void CompareEntries(const Directory &directory) {
    const std::vector<Entry> &a = original_.nodes[directory.original].entries;
    const std::vector<Entry> &b = copy_.nodes[directory.copy].entries;
    size_t j = 0;
    auto path_of = [&](const Entry &entry) {
      return absl::StrCat(directory.path, "/", entry.name);
    };
    for (const Entry &entry : a) {
      for (; j < b.size() && b[j].name < entry.name; ++j) {
        Add(path_of(b[j]), "not in the original");
      }
      if (j == b.size() || b[j].name != entry.name) {
        Add(path_of(entry), "not there");
        continue;
      }
      Pair(static_cast<size_t>(entry.inode - 1),
           static_cast<size_t>(b[j].inode - 1), path_of(entry));
      ++j;
    }
    for (; j < b.size(); ++j) Add(path_of(b[j]), "not in the original");
  }

  void CompareInodes(const Inode &a, const Inode &b, const std::string &path) {
    auto check = [&](bool is_same, std::string_view what) {
      if (!is_same) Add(path, what);
    };
    bool is_directory = S_ISDIR(a.mode);
    check(is_directory || a.size == b.size, "size");
    check(a.content == b.content, "contents");
    check(a.target == b.target, "target");
    check(a.major == b.major && a.minor == b.minor, "device");
    check(a.mode == b.mode, "mode");
    check(a.owner == b.owner, "owner");
    check(a.group == b.group, "group");
    check(a.modified == b.modified, "time of the last modification");
    check(a.accessed == b.accessed, "time of the last access");
    check(is_directory || a.links == b.links, "number of links");
    CompareAttributes(a.attributes, b.attributes, path);
    uint32_t flags = a.flags.value_or(0);
    uint32_t copied = b.flags.value_or(0);
    // btrfs sets it itself, on a file that did not become smaller.
    if ((flags & FS_NOCOMP_FL) == 0) copied &= ~uint32_t{FS_NOCOMP_FL};
    CompareFlags(flags, copied, kSettableFlags, path);
    const ExtendedFlags x = a.extended_flags.value_or(ExtendedFlags());
    const ExtendedFlags y = b.extended_flags.value_or(ExtendedFlags());
    CompareFlags(x.flags, y.flags, kSettableExtendedFlags, path);
    check(x.extent_size == y.extent_size, "extent size");
    check(x.project == y.project, "project");
    check(x.copy_extent_size == y.copy_extent_size, "copy extent size");
    check(a.data == b.data, "holes");
    check((a.shares == 0) == (b.shares == 0), "shared extents");
    check(a.verity == b.verity, "fs-verity digest");
  }

  void CompareFlags(uint32_t a, uint32_t b, std::span<const FlagName> names,
                    const std::string &path) {
    for (const FlagName &one : names) {
      if (((a ^ b) & one.flag) != 0) {
        Add(path, absl::StrCat("inode flag: ", one.name));
      }
    }
  }

  void CompareAttributes(const std::vector<Attribute> &a,
                         const std::vector<Attribute> &b,
                         const std::string &path) {
    auto add = [&](const Attribute &attribute) {
      Add(path, absl::StrCat("attribute ", attribute.name));
    };
    size_t j = 0;
    for (const Attribute &attribute : a) {
      for (; j < b.size() && b[j].name < attribute.name; ++j) add(b[j]);
      if (j == b.size() || b[j].name != attribute.name) {
        add(attribute);
        continue;
      }
      if (b[j].value != attribute.value) add(attribute);
      ++j;
    }
    for (; j < b.size(); ++j) add(b[j]);
  }

  const Tree &original_;
  const Tree &copy_;
  // By node, which node of the other tree has the same name.
  std::vector<std::optional<size_t>> copy_of_;
  std::vector<std::optional<size_t>> original_of_;
  std::deque<Directory> directories_;
  std::vector<Difference> differences_;
};

}  // namespace

std::vector<Difference> CompareTrees(const Tree &original, const Tree &copy) {
  return Comparer(original, copy).Compare();
}

}  // namespace refold
