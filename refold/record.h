// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Records a tree of files: each name, all that the file system says of it, and
// its contents (DESIGN.md, "What is recorded and presented").
#ifndef REFOLD_RECORD_H_
#define REFOLD_RECORD_H_

#include <string>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/file_bytes.h"

namespace refold {

// Keeps the bytes of one regular file, and returns their id. It may read them
// only until it returns.
using KeepBytes =
    absl::FunctionRef<absl::StatusOr<ObjectId>(const Bytes &bytes)>;

struct RecordOptions {
  // For ManifestInfo.
  std::string written_by;
  // A directory that must not be in the tree, such as the store that the
  // contents go to. Empty for none.
  std::string outside;
  // Where the contents are read from.
  ReadFrom from = ReadFrom::kAnywhere;
};

// The tree under the directory at `path`, on whatever file systems it is. A
// file with several names is kept once. Changes nothing in the tree but when
// what we may not read otherwise was accessed, symbolic links among it.
//
// It fails at the first file that it cannot read whole, or that changed while
// the tree was read, and names it: kAborted for a change. Everything is looked
// at once more at the end. A change shows if it moves a time that the file
// system has, which some move only every few milliseconds. What was kept until
// then is kept. kInvalidArgument if the tree has `outside` in it.
absl::StatusOr<Tree> RecordTree(const std::string &path, KeepBytes keep,
                                const RecordOptions &options);

}  // namespace refold

#endif  // REFOLD_RECORD_H_
