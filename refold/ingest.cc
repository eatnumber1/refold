// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ingest.h"

#include <cstdint>
#include <string>
#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/record.h"
#include "refold/store.h"
#include "refold/text_bytes.h"

namespace refold {

absl::StatusOr<IngestedTree> IngestTree(Store &store,
                                        const std::string &store_path,
                                        const std::string &path, bool dry_run) {
  uint64_t bytes = 0;
  auto keep = [&](const Bytes &content) -> absl::StatusOr<ObjectId> {
    bytes += content.size();
    return dry_run ? IdOf(content) : store.Put(content);
  };
  ASSIGN_OR_RETURN(
      Tree tree,
      RecordTree(path, keep, {.written_by = "refold", .outside = store_path}));
  ASSIGN_OR_RETURN(std::string text, EncodeManifest(tree));
  TextBytes manifest(std::move(text));
  ASSIGN_OR_RETURN(ObjectId id, dry_run ? IdOf(manifest) : store.Put(manifest));
  return IngestedTree{.manifest = id,
                      .inodes = tree.nodes.size(),
                      .bytes = bytes,
                      .not_looked_for = std::move(tree.info.not_looked_for)};
}

}  // namespace refold
