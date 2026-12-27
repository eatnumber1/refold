// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which files share extents, as reflinks do (DESIGN.md, section 5.1).
#ifndef REFOLD_SHARED_EXTENTS_H_
#define REFOLD_SHARED_EXTENTS_H_

#include <cstdint>
#include <vector>

namespace refold {

// Where some bytes of a file are on its disk.
struct SharedExtent {
  // Any number that is the same for all that is on one disk.
  uint64_t disk = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
  // From 0.
  uint64_t file = 0;
};

// The number of each file's group: two files whose extents overlap, or that
// both overlap a third one's, are in the same. They are numbered from 1 in the
// order of their first files. 0 for a file that shares with no other of the
// `files`.
std::vector<uint64_t> GroupByExtents(std::vector<SharedExtent> extents,
                                     uint64_t files);

}  // namespace refold

#endif  // REFOLD_SHARED_EXTENTS_H_
