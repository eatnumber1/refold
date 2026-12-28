// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes a tree of files into a store (DESIGN.md, "The command-line tool").
#ifndef REFOLD_INGEST_H_
#define REFOLD_INGEST_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/checkpoints.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/store.h"

namespace refold {

struct IngestOptions {
  // Where the store is.
  std::string store_path;
  // Archives, and directories with archives in them at any depth. Those that
  // are not archives are passed over, and so are symbolic links in them.
  std::vector<std::string> archives = {};
  // Reads everything and stores nothing.
  bool dry_run = false;
  // Of the tree, as in Store::AddRoot.
  std::optional<Mode> mode = {};
  // As in ArchiveIndex.
  CheckpointSpacing checkpoint_spacing = {};
};

// An archive that was looked through for the files of the tree.
struct SearchedArchive {
  std::string path;
  ObjectId id;
  // How many different contents of the tree are in it, or are itself.
  uint64_t files = 0;
  // Whether some of the tree is made from it. It is then in the store, or the
  // file at `located` has its bytes and has to stay: that is another one if the
  // store knew that already.
  bool is_needed = false;
  bool is_stored = false;
  std::string located = {};
  // As in ArchiveIndex.
  std::vector<std::string> problems;
};

// A file of the tree whose bytes are stored as they are.
struct LooseFile {
  std::string path;
  uint64_t size = 0;
  std::string reason;
};

struct IngestedTree {
  // An object too: the description of the tree (refold/core/manifest.h), which
  // has the ids of the contents.
  ObjectId manifest;
  uint64_t inodes = 0;
  // Of the contents, those of a file with several names once.
  uint64_t bytes = 0;
  // As in ManifestInfo.
  std::vector<std::string> not_looked_for;
  // Of `bytes`, how many are made from archives. The rest is stored, or was.
  uint64_t from_archives = 0;
  // What is stored beside the archives, so that a read in a long block need not
  // unpack all that lies before it.
  uint64_t checkpoint_bytes = 0;
  // In the order of their paths; none if no archives were given.
  std::vector<SearchedArchive> archives;
  std::vector<LooseFile> loose;
};

// Stores what is needed to make the contents of every regular file in the tree
// at `path`, and then its manifest. A file that an archive has is made from
// that archive, which the store locates where it is; one that the tree has
// too is stored, so that all of the tree is. What the store
// has or makes without a located file stays as it is there. Any other file is
// stored itself. The files and the archives stay where they are. Fails as
// RecordTree does, and what was stored until then is left over.
absl::StatusOr<IngestedTree> IngestTree(Store &store, const std::string &path,
                                        const IngestOptions &options);

}  // namespace refold

#endif  // REFOLD_INGEST_H_
