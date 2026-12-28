// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ingest.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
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
#include "refold/core/place.h"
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
// `path` itself if that is a symbolic link and `flags` are 0. Passes over the
// directory `outside`.
absl::Status FindFiles(const std::string &path, int flags,
                       const std::optional<struct stat> &outside,
                       std::vector<std::string> &files) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstatat(
                                         bedrock::DirFd::kCwd, path, flags));
  if (S_ISREG(stat.st_mode)) files.push_back(path);
  if (!S_ISDIR(stat.st_mode)) return absl::OkStatus();
  if (outside.has_value() && stat.st_dev == outside->st_dev &&
      stat.st_ino == outside->st_ino) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   NamesIn(bedrock::DirFd::kCwd, path));
  absl::c_sort(names);
  for (const std::string &name : names) {
    RETURN_IF_ERROR(FindFiles(absl::StrCat(path, "/", name),
                              AT_SYMLINK_NOFOLLOW, outside, files));
  }
  return absl::OkStatus();
}

absl::Status AddArchives(const std::vector<std::string> &paths,
                         const std::string &store_path, ArchiveIndex &index) {
  // There may be more than can be open.
  constexpr size_t kOpenFiles = 128;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor here,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, ".",
                                O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  std::shared_ptr<FilePool> pool =
      FilePool::Create(std::move(here), kOpenFiles);
  // The store's own files are not to be located. There is none in a dry run
  // without a store.
  std::optional<struct stat> store;
  if (absl::StatusOr<struct stat> stat =
          bedrock::syscalls::fstatat(bedrock::DirFd::kCwd, store_path);
      stat.ok()) {
    store = *stat;
  }
  std::vector<std::string> files;
  for (const std::string &path : paths) {
    RETURN_IF_ERROR(FindFiles(path, 0, store, files));
  }
  for (const std::string &file : files) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     pool->Open(file, ReadFrom::kAnywhere));
    ASSIGN_OR_RETURN(bool is_archive, ArchiveIndex::IsArchive(*bytes));
    if (is_archive) RETURN_IF_ERROR(index.Add(file, std::move(bytes)));
  }
  index.ReadVolumes();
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

// `path` from the root of the file system on, without symbolic links.
absl::StatusOr<std::string> WholePath(const std::string &path) {
  std::error_code error;
  std::string whole = std::filesystem::canonical(path, error).string();
  if (error) return absl::ErrnoToStatus(error.value(), path);
  return whole;
}

// Has the store take the archives that are needed, as `archives` says of each,
// and then the recipes. One that is located anew is changed in `archives`.
absl::Status CommitPlan(Store &store, const ArchiveIndex &index,
                        const ArchiveIndex::Plan &plan,
                        std::vector<SearchedArchive> &archives) {
  for (size_t i : plan.archives) {
    const ArchiveIndex::Archive &archive = index.archives()[i];
    ObjectId id;
    if (archives[i].is_stored) {
      ASSIGN_OR_RETURN(id, store.Put(*archive.bytes));
    } else {
      ASSIGN_OR_RETURN(std::optional<Place> place,
                       store.FindGoodPlace(archive.id));
      // It may have been changed and look the same.
      if (place.has_value() && store.Verify(archive.id).ok()) continue;
      ASSIGN_OR_RETURN(archives[i].located, WholePath(archive.name));
      ASSIGN_OR_RETURN(id, store.Locate(archive.name));
    }
    if (id != archive.id) {
      return absl::AbortedError(absl::StrCat(bedrock::EscapeBytes(archive.name),
                                             " changed while it was read"));
    }
  }
  for (const std::shared_ptr<const Bytes> &bytes : plan.kept) {
    RETURN_IF_ERROR(store.Put(*bytes).status());
  }
  return store.Commit(plan.conversions);
}

}  // namespace

absl::StatusOr<IngestedTree> IngestTree(Store &store, const std::string &path,
                                        const IngestOptions &options) {
  // Not a number is not above 0 either.
  if (options.checkpoint_spacing.bytes == 0 ||
      !(options.checkpoint_spacing.seconds > 0)) {
    return absl::InvalidArgumentError(
        "There have to be bytes, and time, between two checkpoints");
  }
  ArchiveIndex index(options.store_path, options.checkpoint_spacing);
  RETURN_IF_ERROR(AddArchives(options.archives, options.store_path, index));

  IngestedTree ingested;
  // Those that an archive has, and of them those that the store has no bytes
  // of.
  absl::flat_hash_set<ObjectId> found;
  absl::flat_hash_set<ObjectId> wanted;
  absl::flat_hash_map<ObjectId, std::string> loose;
  // Whether an archive is no way to make it: something on the way has a damaged
  // recipe, or, for a normal tree, a form of the deep archive. The store may
  // have it by one way, and the archives by another.
  auto must_be_stored = [&](const ObjectId &id) -> absl::StatusOr<bool> {
    absl::flat_hash_set<ObjectId> seen = index.MadeFrom(id);
    seen.insert(id);
    std::vector<ObjectId> next(seen.begin(), seen.end());
    while (!next.empty()) {
      ObjectId one = next.back();
      next.pop_back();
      ASSIGN_OR_RETURN(bool is_stored, store.IsStored(one));
      if (is_stored) continue;
      absl::StatusOr<std::optional<Recipe>> recipe = store.FindRecipe(one);
      if (absl::IsDataLoss(recipe.status())) return true;
      RETURN_IF_ERROR(recipe.status());
      if (!recipe->has_value()) continue;
      ASSIGN_OR_RETURN(bool is_deep, store.IsMadeDeep(one));
      if (is_deep && options.mode != Mode::kDeep) return true;
      for (const ObjectId &input : (*recipe)->inputs) {
        if (seen.insert(input).second) next.push_back(input);
      }
    }
    return false;
  };
  auto keep = [&](const Bytes &content) -> absl::StatusOr<ObjectId> {
    ingested.bytes += content.size();
    if (!index.archives().empty()) {
      ASSIGN_OR_RETURN(ObjectId id, IdOf(content));
      if (index.Has(id)) {
        found.insert(id);
        ASSIGN_OR_RETURN(bool is_stored, store.IsStored(id));
        ASSIGN_OR_RETURN(bool must_store, must_be_stored(id));
        if (!is_stored && !must_store) {
          ingested.from_archives += content.size();
          wanted.insert(id);
          return id;
        }
        // Put finds out whether those bytes are still good.
      } else if (content.size() > 0) {
        ASSIGN_OR_RETURN(loose[id], index.WhyMissing(content));
      }
    }
    return options.dry_run ? IdOf(content) : store.Put(content);
  };
  ASSIGN_OR_RETURN(Tree tree, RecordTree(path, keep,
                                         {.written_by = "refold",
                                          .outside = options.store_path}));

  ASSIGN_OR_RETURN(ArchiveIndex::Plan plan,
                   index.PlanOf(wanted, [&](const auto &ids) {
                     return store.ProveWhole(ids, options.dry_run);
                   }));
  for (const std::shared_ptr<const Bytes> &bytes : plan.kept) {
    ingested.checkpoint_bytes += bytes->size();
  }
  for (const ArchiveIndex::Archive &archive : index.archives()) {
    ingested.archives.push_back(
        {.path = archive.name, .id = archive.id, .problems = archive.problems});
  }
  for (size_t i : plan.archives) {
    SearchedArchive &archive = ingested.archives[i];
    archive.is_needed = true;
    ASSIGN_OR_RETURN(archive.is_stored, store.IsStored(archive.id));
    // Whoever has a tree in a store may remove the tree, and by whatever way
    // the archive was reached, it may be the tree's.
    archive.is_stored = archive.is_stored || wanted.contains(archive.id);
    if (archive.is_stored) continue;
    ASSIGN_OR_RETURN(std::optional<Place> place,
                     store.FindGoodPlace(archive.id));
    if (place.has_value()) {
      archive.located = place->path;
    } else {
      ASSIGN_OR_RETURN(archive.located, WholePath(archive.path));
    }
  }
  if (!options.dry_run) {
    RETURN_IF_ERROR(CommitPlan(store, index, plan, ingested.archives));
  }
  ASSIGN_OR_RETURN(std::string text, EncodeManifest(tree));
  TextBytes manifest(std::move(text));
  ASSIGN_OR_RETURN(ingested.manifest,
                   options.dry_run ? IdOf(manifest) : store.Put(manifest));
  if (!options.dry_run) {
    RETURN_IF_ERROR(
        store.AddRoot(ingested.manifest, /*is_manifest=*/true, options.mode));
  }

  for (const ObjectId &id : found) {
    ++ingested.archives[index.ArchiveOf(id)].files;
  }
  ingested.loose = LooseFilesOf(tree, loose);
  ingested.inodes = tree.nodes.size();
  ingested.not_looked_for = std::move(tree.info.not_looked_for);
  return ingested;
}

}  // namespace refold
