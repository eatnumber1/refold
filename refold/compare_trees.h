// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a tree has lost in a copy of it.
#ifndef REFOLD_COMPARE_TREES_H_
#define REFOLD_COMPARE_TREES_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_format.h"
#include "refold/core/manifest.h"

namespace refold {

struct Difference {
  // Such as "./a/b".
  std::string path;
  // Such as "owner", or "not there".
  std::string what;
  bool operator==(const Difference &) const = default;
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const Difference &one) {
    absl::Format(&sink, "%s: %s", one.path, one.what);
  }
};

// The `what` of a file's times.
inline constexpr std::string_view kModifiedDiffers =
    "time of the last modification";
inline constexpr std::string_view kAccessedDiffers = "time of the last access";

// Every difference between two trees that a file system can be told to avoid,
// in the order of the original's directories. A file with several names is
// compared under the first one.
//
// Left out is what no program can set: the times of the last change and of
// birth, inode and device numbers, the allocated size, the size and links of a
// directory, the order in which it is listed, and flags that the file system
// sets itself.
std::vector<Difference> CompareTrees(const Tree &original, const Tree &copy);

}  // namespace refold

#endif  // REFOLD_COMPARE_TREES_H_
