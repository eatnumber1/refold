// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes a tree of files into a store (DESIGN.md, "The command-line tool").
#ifndef REFOLD_INGEST_H_
#define REFOLD_INGEST_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/recipe.h"
#include "refold/store.h"

namespace refold {

struct IngestedTree {
  // An object too: the description of the tree (refold/core/manifest.h), which
  // has the ids of the contents.
  ObjectId manifest;
  uint64_t inodes = 0;
  // Of the contents, those of a file with several names once.
  uint64_t bytes = 0;
  // As in ManifestInfo.
  std::vector<std::string> not_looked_for;
};

// Stores the contents of every regular file in the tree at `path`, and then its
// manifest. The files stay where they are. Fails as RecordTree does, and what
// was stored until then is left over. `store_path` is where `store` is. A dry
// run reads everything and stores nothing.
absl::StatusOr<IngestedTree> IngestTree(Store &store,
                                        const std::string &store_path,
                                        const std::string &path, bool dry_run);

}  // namespace refold

#endif  // REFOLD_INGEST_H_
