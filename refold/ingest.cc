// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ingest.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_index.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/file_pool.h"
#include "refold/record.h"
#include "refold/store.h"
#include "refold/text_bytes.h"
#include "refold/tree_paths.h"

namespace refold {
namespace {

// Adds the path of each regular file at and under `path`, in order. It follows
// `path` itself if that is a symbolic link and `flags` are 0.
absl::Status FindFiles(const std::string &path, int flags,
                       std::vector<std::string> &files) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstatat(
                                         bedrock::DirFd::kCwd, path, flags));
  if (S_ISREG(stat.st_mode)) files.push_back(path);
  if (!S_ISDIR(stat.st_mode)) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   NamesIn(bedrock::DirFd::kCwd, path));
  absl::c_sort(names);
  for (const std::string &name : names) {
    RETURN_IF_ERROR(
        FindFiles(absl::StrCat(path, "/", name), AT_SYMLINK_NOFOLLOW, files));
  }
  return absl::OkStatus();
}

absl::Status AddArchives(const std::vector<std::string> &paths,
                         ArchiveIndex &index) {
  // There may be more than can be open.
  constexpr size_t kOpenFiles = 128;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor here,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, ".",
                                O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  std::shared_ptr<FilePool> pool =
      FilePool::Create(std::move(here), kOpenFiles);
  std::vector<std::string> files;
  for (const std::string &path : paths) {
    RETURN_IF_ERROR(FindFiles(path, 0, files));
  }
  for (const std::string &file : files) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     pool->Open(file, ReadFrom::kAnywhere));
    ASSIGN_OR_RETURN(bool is_archive, ArchiveIndex::IsArchive(*bytes));
    if (is_archive) RETURN_IF_ERROR(index.Add(file, std::move(bytes)));
  }
  return absl::OkStatus();
}

// Those of the files whose contents are keys of `reasons`.
std::vector<LooseFile> LooseFilesOf(
    const Tree &tree,
    const absl::flat_hash_map<ObjectId, std::string> &reasons) {
  // The first name of each inode, in the order of the inodes.
  TreePaths paths;
  paths.Add(0, "");
  for (size_t i = 0; i < tree.nodes.size(); ++i) {
    for (const Entry &entry : tree.nodes[i].entries) {
      if (entry.inode == paths.size() + 1) paths.Add(i, entry.name);
    }
  }
  std::vector<LooseFile> files;
  for (size_t i = 0; i < tree.nodes.size(); ++i) {
    const Inode &inode = tree.nodes[i].inode;
    if (!inode.content.has_value()) continue;
    auto reason = reasons.find(*inode.content);
    if (reason == reasons.end()) continue;
    files.push_back({.path = paths.PathOf(i),
                     .size = inode.size,
                     .reason = reason->second});
  }
  return files;
}

// Has the store make `wanted` from the archives.
absl::Status CommitPlan(Store &store, const ArchiveIndex &index,
                        const ArchiveIndex::Plan &plan) {
  for (size_t i : plan.archives) {
    const ArchiveIndex::Archive &archive = index.archives()[i];
    ASSIGN_OR_RETURN(ObjectId id, store.Put(*archive.bytes));
    if (id != archive.id) {
      return absl::AbortedError(absl::StrCat(bedrock::EscapeBytes(archive.name),
                                             " changed while it was read"));
    }
  }
  return store.Commit(plan.conversions);
}

}  // namespace

absl::StatusOr<IngestedTree> IngestTree(Store &store, const std::string &path,
                                        const IngestOptions &options) {
  ArchiveIndex index(options.store_path);
  RETURN_IF_ERROR(AddArchives(options.archives, index));

  IngestedTree ingested;
  absl::flat_hash_set<ObjectId> wanted;
  absl::flat_hash_map<ObjectId, std::string> loose;
  auto keep = [&](const Bytes &content) -> absl::StatusOr<ObjectId> {
    ingested.bytes += content.size();
    if (!index.archives().empty()) {
      ASSIGN_OR_RETURN(ObjectId id, IdOf(content));
      if (index.Has(id)) {
        ingested.from_archives += content.size();
        wanted.insert(id);
        return id;
      }
      if (content.size() > 0) {
        ASSIGN_OR_RETURN(loose[id], index.WhyMissing(content));
      }
    }
    return options.dry_run ? IdOf(content) : store.Put(content);
  };
  ASSIGN_OR_RETURN(Tree tree, RecordTree(path, keep,
                                         {.written_by = "refold",
                                          .outside = options.store_path}));

  ArchiveIndex::Plan plan = index.PlanOf(wanted);
  if (!options.dry_run) RETURN_IF_ERROR(CommitPlan(store, index, plan));
  ASSIGN_OR_RETURN(std::string text, EncodeManifest(tree));
  TextBytes manifest(std::move(text));
  ASSIGN_OR_RETURN(ingested.manifest,
                   options.dry_run ? IdOf(manifest) : store.Put(manifest));

  for (const ArchiveIndex::Archive &archive : index.archives()) {
    ingested.archives.push_back(
        {.path = archive.name, .id = archive.id, .problems = archive.problems});
  }
  for (size_t i : plan.archives) ingested.archives[i].is_stored = true;
  for (const ObjectId &id : wanted) {
    ++ingested.archives[index.ArchiveOf(id)].files;
  }
  ingested.loose = LooseFilesOf(tree, loose);
  ingested.inodes = tree.nodes.size();
  ingested.not_looked_for = std::move(tree.info.not_looked_for);
  return ingested;
}

}  // namespace refold
