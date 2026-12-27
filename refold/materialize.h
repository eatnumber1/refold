// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes the files of a recorded tree again: the reverse of ingest.
#ifndef REFOLD_MATERIALIZE_H_
#define REFOLD_MATERIALIZE_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/compare_trees.h"
#include "refold/core/recipe.h"
#include "refold/store.h"

namespace refold {

struct MaterializedTree {
  uint64_t inodes = 0;
  // Of the contents, those of a file with several names once.
  uint64_t bytes = 0;
  // What is not as it was recorded, of what CompareTrees looks at, and why a
  // file could not be made.
  std::vector<Difference> differences;
  // As in the manifest: the original may have had these too.
  std::vector<std::string> not_looked_for;
};

// Makes the tree of the object `manifest` in the directory at `path`, which is
// made unless it is there and empty. kFailedPrecondition if it is not empty.
//
// A file whose bytes cannot be had from the store as they were, all of them, is
// left out, and so is a device that we may not make. None has its name before
// all of its bytes were checked. All else is set as far as
// the file system and our rights allow. Then the whole tree is read again, from
// the disk, and compared with what was recorded. Only a tree without
// differences is the one that was recorded. A file that did not get its owner
// back does not get its setuid and setgid bits either. Files that shared
// extents share what is the same in them at the same place (share_extents.h).
//
// It fails, and leaves what it made until then, if it cannot make a file for
// another reason, such as a full disk or a name that the file system does not
// take.
//
// A dry run reads every object that it needs and makes nothing, so it finds no
// differences but those files.
absl::StatusOr<MaterializedTree> MaterializeTree(const Store &store,
                                                 const ObjectId &manifest,
                                                 const std::string &path,
                                                 bool dry_run);

}  // namespace refold

#endif  // REFOLD_MATERIALIZE_H_
