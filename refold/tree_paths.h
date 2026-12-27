// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where each file of a tree is, for trees of which a path may be longer than
// the kernel takes.
#ifndef REFOLD_TREE_PATHS_H_
#define REFOLD_TREE_PATHS_H_

#include <cstddef>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"

namespace refold {

// The nodes are numbered from 0, the root, in the order in which they are
// added.
class TreePaths {
 public:
  // The next node, `name` in the directory `parent`, which was added before.
  // Both are ignored for the root.
  void Add(size_t parent, std::string name);

  size_t size() const { return places_.size(); }
  size_t ParentOf(size_t node) const { return places_[node].parent; }
  const std::string &NameOf(size_t node) const { return places_[node].name; }
  // Such as "./a/b", and "." for the root.
  std::string PathOf(size_t node) const;
  // Opens it with O_PATH, by one name after another from `root`. It follows no
  // symbolic link.
  absl::StatusOr<bedrock::FileDescriptor> Open(
      const bedrock::FileDescriptor &root, size_t node) const;

 private:
  struct Place {
    size_t parent = 0;
    std::string name;
  };
  // Those that lead to it from the root, the last one first.
  std::vector<const Place *> PlacesTo(size_t node) const;

  std::vector<Place> places_;
};

}  // namespace refold

#endif  // REFOLD_TREE_PATHS_H_
