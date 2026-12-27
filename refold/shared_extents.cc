// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_extents.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <tuple>
#include <vector>

#include "absl/algorithm/container.h"

namespace refold {
namespace {

// A union-find in which the root of a group is its first file.
class Groups {
 public:
  explicit Groups(size_t files) : parents_(files) {
    std::iota(parents_.begin(), parents_.end(), size_t{0});
  }
  size_t Find(size_t file) {
    while (parents_[file] != file) {
      parents_[file] = parents_[parents_[file]];
      file = parents_[file];
    }
    return file;
  }
  void Join(size_t left, size_t right) {
    left = Find(left);
    right = Find(right);
    parents_[std::max(left, right)] = std::min(left, right);
  }

 private:
  std::vector<size_t> parents_;
};

}  // namespace

std::vector<uint64_t> GroupByExtents(std::vector<SharedExtent> extents,
                                     uint64_t files) {
  absl::c_sort(extents, [](const SharedExtent &a, const SharedExtent &b) {
    return std::tie(a.disk, a.offset) < std::tie(b.disk, b.offset);
  });
  Groups groups(static_cast<size_t>(files));
  // The one that reaches furthest of those before: if the next one overlaps
  // any of them, it overlaps this one.
  const SharedExtent *furthest = nullptr;
  for (const SharedExtent &extent : extents) {
    if (furthest == nullptr || furthest->disk != extent.disk ||
        extent.offset - furthest->offset >= furthest->size) {
      furthest = &extent;
      continue;
    }
    groups.Join(static_cast<size_t>(furthest->file),
                static_cast<size_t>(extent.file));
    if (extent.size > furthest->size - (extent.offset - furthest->offset)) {
      furthest = &extent;
    }
  }

  std::vector<uint64_t> sizes(static_cast<size_t>(files));
  for (size_t file = 0; file < sizes.size(); ++file) ++sizes[groups.Find(file)];
  std::vector<uint64_t> numbers(sizes.size());
  uint64_t last = 0;
  for (size_t file = 0; file < sizes.size(); ++file) {
    size_t first = groups.Find(file);
    if (sizes[first] < 2) continue;
    numbers[file] = first == file ? ++last : numbers[first];
  }
  return numbers;
}

}  // namespace refold
