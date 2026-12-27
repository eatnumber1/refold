// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/store.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/checked_bytes.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"
#include "refold/core/hash_tree.h"
#include "refold/core/pieces.h"
#include "refold/core/place.h"
#include "refold/core/reach.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/file_bytes.h"
#include "refold/file_lock.h"
#include "refold/file_pool.h"
#include "refold/hash.h"
#include "refold/text_bytes.h"

namespace refold {
namespace {

constexpr std::string_view kObjects = "objects";
constexpr std::string_view kRecipes = "recipes";
constexpr std::string_view kPlaces = "places";
constexpr std::string_view kHashes = "hashes";
constexpr std::string_view kNew = "new";
constexpr std::string_view kNewHashes = "new-hashes";
constexpr std::string_view kMarker = "refold-store";
// The number is that of the form of the whole store.
constexpr std::string_view kMarkerText = "refold store 2\n";
constexpr size_t kBlock = size_t{1} << 20;
// Far below 1024, what a process may usually have.
constexpr size_t kOpenFiles = 128;
constexpr mode_t kDirectoryMode = 0777;
constexpr mode_t kFileMode = 0444;
// Written again after a crash.
constexpr mode_t kMarkerMode = 0644;

std::string DirectoryOf(std::string_view kind, const ObjectId &id) {
  return absl::StrCat(kind, "/", id.Hex().substr(0, 2));
}
// Without the object.
Place PlaceOf(const struct stat &stat, const std::string &path) {
  return {.object = {},
          .size = static_cast<uint64_t>(stat.st_size),
          .modified_seconds = stat.st_mtim.tv_sec,
          .modified_nanoseconds = static_cast<uint32_t>(stat.st_mtim.tv_nsec),
          .path = path};
}

// OK also where nothing can be synced: on a file system that is only read or
// does not know how, or in a directory that may be passed but not opened.
absl::Status OkIfNoSync(const absl::Status &status) {
  for (int error : {EINVAL, EOPNOTSUPP, EROFS, EACCES}) {
    if (bedrock::OkIfErrno(status, error).ok()) return absl::OkStatus();
  }
  return status;
}

// kNotFound if the file is gone, cannot be reached or is not as it was.
absl::Status CheckPlace(const Place &place) {
  auto gone = [&](std::string_view how) {
    return absl::NotFoundError(absl::StrCat("Object ", place.object.Hex(),
                                            " was the file ", place.path,
                                            ", which ", how));
  };
  absl::StatusOr<struct stat> stat =
      bedrock::syscalls::fstatat(bedrock::DirFd::kCwd, place.path);
  if (std::optional<int> error = bedrock::CarriedErrno(stat.status());
      error == ENOENT || error == ENOTDIR) {
    return gone("is not there any more");
  }
  if (!stat.ok()) {
    return gone(absl::StrCat("cannot be reached: ", stat.status().ToString()));
  }
  Place now = PlaceOf(*stat, place.path);
  now.object = place.object;
  if (now != place) return gone("has changed since");
  return absl::OkStatus();
}

std::string PathOf(std::string_view kind, const ObjectId &id) {
  return absl::StrCat(DirectoryOf(kind, id), "/", id.Hex().substr(2));
}

absl::Status SyncDirectory(bedrock::DirFd parent, std::string_view path) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor directory,
                   bedrock::syscalls::openat(
                       parent, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  return bedrock::syscalls::fsync(directory);
}

// Makes the directory, durably, unless it is there.
absl::Status MakeDirectory(bedrock::DirFd parent, std::string_view path,
                           std::string_view path_of_parent) {
  absl::Status made = bedrock::syscalls::mkdirat(parent, path, kDirectoryMode);
  RETURN_IF_ERROR(bedrock::OkIfErrno(made, EEXIST));
  return SyncDirectory(parent, path_of_parent);
}

absl::Status WriteAll(const bedrock::FileDescriptor &file, uint64_t offset,
                      std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, data.data(), data.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    data = data.subspan(count);
  }
  return absl::OkStatus();
}

absl::Status WrongId(const ObjectId &id, const ObjectId &found,
                     std::string_view source) {
  return absl::DataLossError(absl::StrCat("The bytes of object ", id.Hex(),
                                          " are those of ", found.Hex(), ": ",
                                          source));
}

// What is to be kept of the hashes of `bytes`, once they are read to their end.
// kDataLoss if they are not those of `id`.
absl::StatusOr<std::string> HashesOf(const Bytes &bytes, const ObjectId &id,
                                     std::string_view source) {
  TreeHasher hasher;
  RETURN_IF_ERROR(ForEachBlock(
      bytes, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        hasher.Update(data);
        return absl::OkStatus();
      }));
  TreeHasher::Tree tree = hasher.Finish();
  if (tree.id != id) return WrongId(id, tree.id, source);
  return std::move(tree.kept);
}

absl::Status CheckSame(const Bytes &original, const Bytes &rebuilt) {
  std::vector<uint8_t> room(2 * kBlock);
  Comparison comparison = Compare(original, rebuilt, room);
  if (comparison.same.has_value()) return absl::OkStatus();
  RETURN_IF_ERROR(comparison.original);
  return comparison.rebuilt;
}

enum class Marker : uint8_t { kNone, kBegun, kWhole };

// What the directory has of the marker, synced if it is whole. kBegun is what a
// crash can leave. kFailedPrecondition for a file of that name that is no
// marker, or one of another form.
absl::StatusOr<Marker> FindMarker(const bedrock::FileDescriptor &directory) {
  absl::StatusOr<bedrock::FileDescriptor> file = bedrock::syscalls::openat(
      directory, kMarker, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (bedrock::CarriedErrno(file.status()) == ENOENT) return Marker::kNone;
  RETURN_IF_ERROR(file.status());
  // One byte more than it may have, to find a longer one.
  std::string text(kMarkerText.size() + 1, '\0');
  ASSIGN_OR_RETURN(size_t size, bedrock::syscalls::pread(*file, text.data(),
                                                         text.size(), 0));
  text.resize(size);
  if (text == kMarkerText) {
    // A process that was stopped right after it wrote it did not sync it.
    RETURN_IF_ERROR(bedrock::syscalls::fsync(*file));
    return Marker::kWhole;
  }
  if (size <= kMarkerText.size() &&
      (kMarkerText.starts_with(text) ||
       absl::c_all_of(text, [](char c) { return c == '\0'; }))) {
    return Marker::kBegun;
  }
  return absl::FailedPreconditionError(
      absl::StrCat("The file ", kMarker,
                   " in the directory is not one that this version knows"));
}

// Writes `bytes` to the new file `name`, reads it back from the disk, and calls
// `see` for all that it writes.
absl::Status WriteFile(const bedrock::FileDescriptor &directory,
                       std::string_view name, const Bytes &bytes,
                       absl::FunctionRef<void(std::span<const uint8_t>)> see) {
  // What a crash left there is of no use.
  RETURN_IF_ERROR(bedrock::OkIfErrno(
      bedrock::syscalls::unlinkat(directory, name, 0), ENOENT));
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(
          directory, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, kFileMode));
  Blake3 hash;
  RETURN_IF_ERROR(
      ForEachBlock(bytes, [&](uint64_t offset, std::span<const uint8_t> data) {
        hash.Update(data);
        see(data);
        return WriteAll(file, offset, data);
      }));
  RETURN_IF_ERROR(bedrock::syscalls::fsync(file));
  RETURN_IF_ERROR(bedrock::syscalls::close(std::move(file)));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> written,
                   OpenFile(directory, name, ReadFrom::kDisk));
  return ReadWhole(
      *written, {.hash = hash.Digest()},
      [](uint64_t, std::span<const uint8_t>) { return absl::OkStatus(); });
}

// Before anything else is made in it, so that nobody's own file is ever taken
// for one of the store's, and removed.
absl::Status MarkEmptyDirectory(const bedrock::FileDescriptor &directory) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, NamesIn(directory, "."));
  for (const std::string &name : names) {
    // An empty ext4 has a lost+found.
    if (name != kMarker && name != "lost+found") {
      return absl::FailedPreconditionError(
          "The directory is no store, and holds other files");
    }
  }
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor marker,
      bedrock::syscalls::openat(directory, kMarker,
                                O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC,
                                kMarkerMode));
  RETURN_IF_ERROR(WriteAll(marker, 0, bedrock::BlobOf(kMarkerText)));
  RETURN_IF_ERROR(bedrock::syscalls::fsync(marker));
  return SyncDirectory(directory, ".");
}

}  // namespace

absl::Status ForEachBlock(const Bytes &bytes, BlockVisitor visit) {
  std::vector<uint8_t> block(kBlock);
  for (uint64_t offset = 0; offset < bytes.size();) {
    std::span<uint8_t> data = std::span(block).first(static_cast<size_t>(
        std::min<uint64_t>(block.size(), bytes.size() - offset)));
    RETURN_IF_ERROR(bytes.ReadAt(offset, data));
    RETURN_IF_ERROR(visit(offset, data));
    offset += data.size();
  }
  return absl::OkStatus();
}

absl::StatusOr<ObjectId> IdOf(const Bytes &bytes) {
  Blake3 hash;
  RETURN_IF_ERROR(ForEachBlock(
      bytes, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        hash.Update(data);
        return absl::OkStatus();
      }));
  return ObjectId{.hash = hash.Digest()};
}

absl::Status ReadWhole(const Bytes &bytes, const ObjectId &id,
                       BlockVisitor visit) {
  Blake3 hash;
  RETURN_IF_ERROR(
      ForEachBlock(bytes, [&](uint64_t offset, std::span<const uint8_t> data) {
        hash.Update(data);
        return visit(offset, data);
      }));
  ObjectId found = {.hash = hash.Digest()};
  if (found == id) return absl::OkStatus();
  return WrongId(id, found, "read as a whole");
}

absl::StatusOr<std::unique_ptr<Store>> Store::Open(const std::string &path,
                                                   Functions functions,
                                                   IfMissing if_missing,
                                                   std::string_view version) {
  if (if_missing == IfMissing::kMake) {
    RETURN_IF_ERROR(bedrock::OkIfErrno(
        bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, path, kDirectoryMode),
        EEXIST));
  }
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  RETURN_IF_ERROR(LockWhole(directory));
  ASSIGN_OR_RETURN(Marker marker, FindMarker(directory));
  if (marker != Marker::kWhole) {
    if (if_missing == IfMissing::kFail) {
      return absl::NotFoundError("The directory is no store");
    }
    RETURN_IF_ERROR(MarkEmptyDirectory(directory));
  }
  RETURN_IF_ERROR(MakeDirectory(directory, kObjects, "."));
  RETURN_IF_ERROR(MakeDirectory(directory, kRecipes, "."));
  RETURN_IF_ERROR(MakeDirectory(directory, kPlaces, "."));
  RETURN_IF_ERROR(MakeDirectory(directory, kHashes, "."));
  RETURN_IF_ERROR(SyncDirectory(directory, ".."));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor of_files,
                   bedrock::syscalls::dup(directory));
  return std::unique_ptr<Store>(new Store(
      std::move(directory), FilePool::Create(std::move(of_files), kOpenFiles),
      std::move(functions), version));
}

absl::StatusOr<TreeHasher::Tree> Store::WriteNew(const Bytes &bytes) {
  TreeHasher hasher;
  RETURN_IF_ERROR(
      WriteFile(directory_, kNew, bytes,
                [&](std::span<const uint8_t> data) { hasher.Update(data); }));
  return hasher.Finish();
}

absl::Status Store::NameNew(std::string_view name, std::string_view directory,
                            const ObjectId &id) {
  std::string parent = DirectoryOf(directory, id);
  RETURN_IF_ERROR(MakeDirectory(directory_, parent, directory));
  // In place of a file of that name: it is no better than the new one.
  RETURN_IF_ERROR(bedrock::syscalls::renameat2(directory_, name, directory_,
                                               PathOf(directory, id), 0));
  return SyncDirectory(directory_, parent);
}

absl::Status Store::WriteHashes(const ObjectId &id, std::string_view hashes) {
  if (hashes.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(WriteFile(directory_, kNewHashes,
                            TextBytes(std::string(hashes)),
                            [](std::span<const uint8_t>) {}));
  return NameNew(kNewHashes, kHashes, id);
}

absl::Status Store::WriteLostHashes(Hashes &lost) {
  absl::Status status;
  for (const auto &[id, hashes] : lost) {
    status.Update(WriteHashes(id, hashes));
  }
  lost.clear();
  return status;
}

absl::Status Store::StoreNew(const TreeHasher::Tree &written) {
  RETURN_IF_ERROR(WriteHashes(written.id, written.kept));
  return NameNew(kNew, kObjects, written.id);
}

absl::StatusOr<ObjectId> Store::Put(const Bytes &bytes) {
  // It may repair what an object was made of.
  absl::Cleanup clear = [&] { kept_.Clear(); };
  ASSIGN_OR_RETURN(TreeHasher::Tree written, WriteNew(bytes));
  RETURN_IF_ERROR(StoreNew(written));
  return written.id;
}

absl::StatusOr<ObjectId> Store::Locate(const std::string &path) {
  absl::Cleanup clear = [&] { kept_.Clear(); };
  std::error_code error;
  std::string whole_path = std::filesystem::canonical(path, error).string();
  if (error) return absl::ErrnoToStatus(error.value(), path);
  auto place = [&]() -> absl::StatusOr<Place> {
    ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstatat(
                                           bedrock::DirFd::kCwd, whole_path));
    return PlaceOf(stat, whole_path);
  };
  ASSIGN_OR_RETURN(Place before, place());
  // Whoever wrote it may not have waited until it was on the disk.
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor opened,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, whole_path,
                                O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  RETURN_IF_ERROR(OkIfNoSync(bedrock::syscalls::fsync(opened)));
  RETURN_IF_ERROR(OkIfNoSync(
      SyncDirectory(bedrock::DirFd::kCwd,
                    std::filesystem::path(whole_path).parent_path().string())));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> file,
                   OpenFile(bedrock::DirFd::kCwd, whole_path, ReadFrom::kDisk));
  TreeHasher hasher;
  RETURN_IF_ERROR(ForEachBlock(
      *file, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        hasher.Update(data);
        return absl::OkStatus();
      }));
  TreeHasher::Tree tree = hasher.Finish();
  const ObjectId &id = tree.id;
  ASSIGN_OR_RETURN(Place after, place());
  if (after != before || file->size() != before.size) {
    return absl::AbortedError(absl::StrCat(path, " changed while it was read"));
  }
  before.object = id;
  RETURN_IF_ERROR(WriteHashes(id, tree.kept));
  RETURN_IF_ERROR(WriteNew(TextBytes(EncodePlace(before))).status());
  RETURN_IF_ERROR(NameNew(kNew, kPlaces, id));
  ASSIGN_OR_RETURN(std::optional<Place> written, FindPlace(id, Care::kProve));
  if (written == before) return id;
  return absl::DataLossError(absl::StrCat("The place of object ", id.Hex(),
                                          " did not come back as written"));
}

absl::StatusOr<std::vector<ObjectId>> Store::List() const {
  std::vector<ObjectId> ids;
  for (std::string_view kind : {kObjects, kRecipes, kPlaces}) {
    ASSIGN_OR_RETURN(std::vector<std::string> starts,
                     NamesIn(directory_, kind));
    for (const std::string &start : starts) {
      std::string path = absl::StrCat(kind, "/", start);
      ASSIGN_OR_RETURN(std::vector<std::string> ends,
                       NamesIn(directory_, path));
      for (const std::string &end : ends) {
        std::optional<ObjectId> id =
            ObjectId::FromHex(absl::StrCat(start, end));
        if (!id.has_value() ||
            PathOf(kind, *id) != absl::StrCat(path, "/", end)) {
          return absl::DataLossError(absl::StrCat(
              "In the store is something that it did not make, in ", path));
        }
        ids.push_back(*id);
      }
    }
  }
  absl::c_sort(ids);
  auto repeated = std::ranges::unique(ids);
  ids.erase(repeated.begin(), repeated.end());
  return ids;
}

absl::StatusOr<bool> Store::IsStored(const ObjectId &id) const {
  absl::Status status =
      bedrock::syscalls::fstatat(directory_, PathOf(kObjects, id), 0).status();
  if (status.ok()) return true;
  RETURN_IF_ERROR(bedrock::OkIfErrno(status, ENOENT));
  return false;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::OpenNamed(
    std::string_view kind, const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> file,
                   files_->Open(PathOf(kind, id), care == Care::kProve
                                                      ? ReadFrom::kDisk
                                                      : ReadFrom::kAnywhere));
  // A process that was stopped right after it gave the name did not sync it.
  if (care == Care::kProve) {
    RETURN_IF_ERROR(SyncDirectory(directory_, DirectoryOf(kind, id)));
  }
  return file;
}

absl::StatusOr<std::optional<std::string>> Store::ReadNamed(
    std::string_view kind, const ObjectId &id, Care care) const {
  absl::StatusOr<std::shared_ptr<const Bytes>> file = OpenNamed(kind, id, care);
  if (bedrock::CarriedErrno(file.status()) == ENOENT) return std::nullopt;
  RETURN_IF_ERROR(file.status());
  std::string text;
  RETURN_IF_ERROR(ForEachBlock(
      **file, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        text.append(data.begin(), data.end());
        return absl::OkStatus();
      }));
  return text;
}

absl::StatusOr<std::optional<Place>> Store::FindPlace(
    const ObjectId &id) const {
  return FindPlace(id, Care::kServe);
}

absl::StatusOr<std::optional<Place>> Store::FindPlace(const ObjectId &id,
                                                      Care care) const {
  ASSIGN_OR_RETURN(std::optional<std::string> text,
                   ReadNamed(kPlaces, id, care));
  if (!text.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(Place place, DecodePlace(*text));
  if (place.object != id) {
    return absl::DataLossError(absl::StrCat(
        "The place of object ", id.Hex(), " is that of ", place.object.Hex()));
  }
  return place;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::OpenLocated(
    const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::optional<Place> place, FindPlace(id, care));
  if (!place.has_value()) {
    return absl::NotFoundError(
        absl::StrCat("The store does not have object ", id.Hex()));
  }
  RETURN_IF_ERROR(CheckPlace(*place));
  // A path from the root on is opened from there. The check comes after each
  // time that it is, so what was opened is what was checked.
  return files_->Open(
      place->path, care == Care::kProve ? ReadFrom::kDisk : ReadFrom::kAnywhere,
      [expected = *place] { return CheckPlace(expected); });
}

absl::StatusOr<std::optional<Place>> Store::FindGoodPlace(
    const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<Place> place, FindPlace(id));
  if (place.has_value() && !CheckPlace(*place).ok()) return std::nullopt;
  return place;
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> Store::ProveWhole(
    const absl::flat_hash_set<ObjectId> &ids, bool dry_run) {
  // With what they are made of, so that what many share is read once.
  absl::flat_hash_set<ObjectId> all = ids;
  std::vector<ObjectId> order(ids.begin(), ids.end());
  for (size_t i = 0; i < order.size(); ++i) {
    absl::StatusOr<bool> is_stored = IsStored(order[i]);
    if (!is_stored.ok() || *is_stored) continue;
    absl::StatusOr<std::optional<Recipe>> recipe = FindRecipe(order[i]);
    // One that cannot be read makes nothing.
    if (!recipe.ok() || !recipe->has_value()) continue;
    for (const ObjectId &input : (*recipe)->inputs) {
      if (all.insert(input).second) order.push_back(input);
    }
  }
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  Hashes lost;
  absl::flat_hash_set<ObjectId> whole;
  RETURN_IF_ERROR(
      VerifyEach(order, /*with_places=*/false, &lost,
                 [&](const ObjectId &id, const absl::Status &status) {
                   if (status.ok() && ids.contains(id)) {
                     whole.insert(id);
                   }
                   if (dry_run) {
                     lost.clear();
                     return absl::OkStatus();
                   }
                   return WriteLostHashes(lost);
                 }));
  return whole;
}

absl::StatusOr<std::optional<Recipe>> Store::FindRecipe(
    const ObjectId &id) const {
  return FindRecipe(id, Care::kServe, {});
}

absl::StatusOr<std::optional<Recipe>> Store::FindRecipe(
    const ObjectId &id, Care care, const Recipes &before) const {
  auto planned = before.find(id);
  if (planned != before.end()) return planned->second;
  ASSIGN_OR_RETURN(std::optional<std::string> text,
                   ReadNamed(kRecipes, id, care));
  if (!text.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(Recipe recipe, DecodeRecipe(*text));
  if (recipe.object != id) {
    return absl::DataLossError(absl::StrCat("The recipe of object ", id.Hex(),
                                            " makes ", recipe.object.Hex()));
  }
  return recipe;
}

std::shared_ptr<const Bytes> Store::Kept::Find(const ObjectId &id, Care care) {
  absl::MutexLock lock(mutex_);
  auto found = absl::c_find_if(objects_, [&](const Object &object) {
    return object.id == id && object.care == care;
  });
  if (found == objects_.end()) return nullptr;
  std::rotate(found, std::next(found), objects_.end());
  return objects_.back().bytes;
}

void Store::Kept::Keep(const ObjectId &id, Care care,
                       std::shared_ptr<const Bytes> bytes) {
  // Each may have a decoder's memory and a file as large as it is.
  constexpr size_t kMost = 4;
  absl::MutexLock lock(mutex_);
  std::erase_if(objects_, [&](const Object &object) {
    return object.id == id && object.care == care;
  });
  if (objects_.size() == kMost) objects_.erase(objects_.begin());
  objects_.push_back({.id = id, .care = care, .bytes = std::move(bytes)});
}

void Store::Kept::Clear() {
  absl::MutexLock lock(mutex_);
  objects_.clear();
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Get(
    const ObjectId &id) const {
  absl::flat_hash_set<ObjectId> proved;
  Opened opened = {.objects = {}, .proved = proved};
  return Get(id, Care::kServe, {}, opened);
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Get(const ObjectId &id,
                                                        Care care,
                                                        const Recipes &before,
                                                        Opened &opened) const {
  auto [known, is_new] = opened.objects.try_emplace(id);
  if (!is_new) {
    if (known->second != nullptr) return known->second;
    // Commit refuses it, so the store was changed by something else.
    return absl::DataLossError(
        absl::StrCat("The recipe of object ", id.Hex(), " needs that object"));
  }
  // For kProve, only one that is made of what this call has proved: the id was
  // found right in one.
  if (care == Care::kServe || opened.proved.contains(id)) {
    if (std::shared_ptr<const Bytes> kept = kept_.Find(id, care)) {
      opened.objects[id] = kept;
      return kept;
    }
  }
  bool keeps_work = false;
  std::string source = "its stored bytes are damaged";
  absl::StatusOr<std::shared_ptr<const Bytes>> bytes =
      OpenNamed(kObjects, id, care);
  if (bedrock::CarriedErrno(bytes.status()) == ENOENT) {
    source = "the file that was located is damaged";
    if (opened.with_places) bytes = OpenLocated(id, care);
    // Whatever is wrong with the file, a recipe does without it.
    if (!bytes.ok()) {
      ASSIGN_OR_RETURN(std::optional<Recipe> recipe,
                       FindRecipe(id, care, before));
      if (!recipe.has_value()) return bytes.status();
      ASSIGN_OR_RETURN(const Function *function, FunctionOf(*recipe));
      keeps_work = function->keeps_work();
      source = SourceOf(*recipe);
      bytes = Make(*recipe, care, before, opened);
    }
  }
  RETURN_IF_ERROR(bytes.status());
  if (care == Care::kServe) {
    ASSIGN_OR_RETURN(bytes, Checked(id, *std::move(bytes), std::move(source)));
  } else if (!opened.proved.contains(id)) {
    ASSIGN_OR_RETURN(std::string hashes, HashesOf(**bytes, id, source));
    if (opened.lost_hashes != nullptr) {
      absl::StatusOr<std::optional<std::string>> kept =
          ReadNamed(kHashes, id, care);
      if (!kept.ok() || kept->value_or("") != hashes) {
        (*opened.lost_hashes)[id] = std::move(hashes);
      }
    }
    opened.proved.insert(id);
  }
  opened.objects[id] = *bytes;
  if (keeps_work) kept_.Keep(id, care, *bytes);
  return bytes;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Checked(
    const ObjectId &id, std::shared_ptr<const Bytes> bytes,
    std::string source) const {
  uint64_t size = bytes->size();
  // Nothing would ever be read of it.
  if (size == 0) RETURN_IF_ERROR(HashesOf(*bytes, id, source).status());
  auto open = [&]() -> absl::StatusOr<PartChecker> {
    std::shared_ptr<const Bytes> hashes;
    if (HasTree(size)) {
      ASSIGN_OR_RETURN(hashes, OpenNamed(kHashes, id, Care::kServe));
    }
    return PartChecker::Create(id, size, std::move(hashes));
  };
  absl::StatusOr<PartChecker> checker = open();
  if (checker.ok()) {
    return CheckEachRead(std::move(bytes), id, *std::move(checker), parts_,
                         std::move(source));
  }
  return absl::FailedPreconditionError(absl::StrCat(
      "Object ", id.Hex(),
      " cannot be checked, and so not be read, until it is verified: ",
      checker.status().ToString()));
}

std::string Store::SourceOf(const Recipe &recipe) const {
  return absl::StrCat("it is made by version ", recipe.version, " of ",
                      recipe.function, ", which refold ", recipe.proved_by,
                      " proved to make it, and this is refold ", version_);
}

absl::StatusOr<const Function *absl_nonnull> Store::FunctionOf(
    const Recipe &recipe) const {
  auto function = absl::c_find_if(functions_, [&](const auto &candidate) {
    return candidate->name() == recipe.function &&
           candidate->version() == recipe.version;
  });
  if (function != functions_.end()) return function->get();
  return absl::UnimplementedError(absl::StrCat("There is no function ",
                                               recipe.function, " of version ",
                                               recipe.version));
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Make(const Recipe &recipe,
                                                         Care care,
                                                         const Recipes &before,
                                                         Opened &opened) const {
  ASSIGN_OR_RETURN(const Function *function, FunctionOf(recipe));
  std::vector<std::shared_ptr<const Bytes>> inputs;
  for (const ObjectId &input : recipe.inputs) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Get(input, care, before, opened));
    inputs.push_back(std::move(bytes));
  }
  absl::StatusOr<std::shared_ptr<const Bytes>> opened_object =
      function->Open(recipe.parameters, inputs);
  if (!opened_object.ok() || (*opened_object)->size() != recipe.size) {
    // An input that lost some of its bytes may be why. The size of one with
    // hashes was checked when it was opened.
    for (size_t i = 0; i < inputs.size(); ++i) {
      if (HasTree(inputs[i]->size())) continue;
      RETURN_IF_ERROR(ForEachBlock(
          *inputs[i],
          [](uint64_t, std::span<const uint8_t>) { return absl::OkStatus(); }));
    }
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> made, std::move(opened_object));
  if (made->size() != recipe.size) {
    return absl::DataLossError(absl::StrCat(
        "Object ", recipe.object.Hex(), " was made with ", made->size(),
        " bytes, not ", recipe.size, ": ", SourceOf(recipe)));
  }
  return made;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::MakeAgain(
    const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id, care, {}));
  if (!recipe.has_value()) {
    return absl::FailedPreconditionError(
        absl::StrCat("Object ", id.Hex(), " has no recipe"));
  }
  // Marked as being opened, so that nothing on the way is read from its bytes.
  absl::flat_hash_set<ObjectId> proved;
  Opened opened = {.objects = {{id, nullptr}}, .proved = proved};
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> made,
                   Make(*recipe, care, {}, opened));
  if (care == Care::kProve) {
    RETURN_IF_ERROR(HashesOf(*made, id, SourceOf(*recipe)).status());
  }
  return made;
}

absl::StatusOr<std::string> Store::Check(
    const Conversion &conversion, const Recipes &before,
    absl::flat_hash_set<ObjectId> &proved) const {
  const Recipe &recipe = conversion.recipe;
  ASSIGN_OR_RETURN(
      bool is_circle,
      Reaches(recipe.inputs, recipe.object,
              [&](const ObjectId &id) -> absl::StatusOr<std::vector<ObjectId>> {
                ASSIGN_OR_RETURN(std::optional<Recipe> of_input,
                                 FindRecipe(id, Care::kServe, before));
                if (!of_input.has_value()) return std::vector<ObjectId>();
                return of_input->inputs;
              }));
  if (is_circle) {
    return absl::InvalidArgumentError(absl::StrCat(
        "The new recipe of object ", recipe.object.Hex(), " needs it"));
  }

  Opened opened = {.objects = {}, .proved = proved};
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rebuilt,
                   Make(recipe, Care::kProve, before, opened));
  ASSIGN_OR_RETURN(std::string hashes,
                   HashesOf(*rebuilt, recipe.object, SourceOf(recipe)));
  // Without an original it is compared with itself: a function that says that
  // it filled a block and did not may pass by its id, for an object of zeros.
  RETURN_IF_ERROR(CheckSame(
      conversion.original != nullptr ? *conversion.original : *rebuilt,
      *rebuilt));
  // What the store has of it, if only by its old recipe. That is what the rest
  // of the plan reads if it is stored, so it is proved as well.
  Opened old = {.objects = {}, .proved = proved};
  absl::StatusOr<std::shared_ptr<const Bytes>> known =
      Get(recipe.object, Care::kProve, {}, old);
  if (!absl::IsNotFound(known.status())) {
    RETURN_IF_ERROR(known.status());
    RETURN_IF_ERROR(CheckSame(**known, *rebuilt));
  }
  ASSIGN_OR_RETURN(const Function *function, FunctionOf(recipe));
  if (function->keeps_work()) {
    kept_.Keep(recipe.object, Care::kProve, rebuilt);
  }
  proved.insert(recipe.object);
  return hashes;
}

absl::Status Store::WriteRecipe(const Recipe &recipe) {
  RETURN_IF_ERROR(WriteNew(TextBytes(EncodeRecipe(recipe))).status());
  RETURN_IF_ERROR(NameNew(kNew, kRecipes, recipe.object));
  ASSIGN_OR_RETURN(std::optional<Recipe> written,
                   FindRecipe(recipe.object, Care::kProve, {}));
  if (written == recipe) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat("The recipe of object ",
                                          recipe.object.Hex(),
                                          " did not come back as written"));
}

absl::Status Store::Commit(std::span<const Conversion> plan) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  Recipes checked;
  std::vector<std::string> hashes;
  absl::flat_hash_set<ObjectId> proved;
  for (Conversion conversion : plan) {
    conversion.recipe.proved_by = version_;
    if (checked.contains(conversion.recipe.object)) {
      return absl::InvalidArgumentError(absl::StrCat(
          "A plan has two recipes of object ", conversion.recipe.object.Hex()));
    }
    ASSIGN_OR_RETURN(hashes.emplace_back(), Check(conversion, checked, proved));
    checked.emplace(conversion.recipe.object, conversion.recipe);
  }
  for (size_t i = 0; i < plan.size(); ++i) {
    const ObjectId &id = plan[i].recipe.object;
    RETURN_IF_ERROR(WriteHashes(id, hashes[i]));
    RETURN_IF_ERROR(WriteRecipe(checked[id]));
  }
  return absl::OkStatus();
}

absl::Status Store::Verify(const ObjectId &id) {
  absl::Status found;
  RETURN_IF_ERROR(VerifyEach(std::span(&id, 1),
                             [&](const ObjectId &, const absl::Status &status) {
                               found = status;
                               return absl::OkStatus();
                             }));
  return found;
}

absl::Status Store::VerifyEach(
    std::span<const ObjectId> ids,
    absl::FunctionRef<absl::Status(const ObjectId &id,
                                   const absl::Status &status)>
        report) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  Hashes lost;
  return VerifyEach(ids, /*with_places=*/true, &lost,
                    [&](const ObjectId &id, absl::Status status) {
                      status.Update(WriteLostHashes(lost));
                      return report(id, status);
                    });
}

absl::Status Store::VerifyEach(
    std::span<const ObjectId> ids, bool with_places,
    Hashes *absl_nullable lost_hashes,
    absl::FunctionRef<absl::Status(const ObjectId &id,
                                   const absl::Status &status)>
        report) const {
  // Those that are read by way of a recipe, by its first input.
  absl::flat_hash_map<ObjectId, std::vector<ObjectId>> made_from;
  std::vector<ObjectId> next;
  absl::flat_hash_set<ObjectId> named(ids.begin(), ids.end());
  for (const ObjectId &id : ids) {
    absl::StatusOr<bool> is_stored = IsStored(id);
    absl::StatusOr<std::optional<Place>> place = std::nullopt;
    if (with_places) place = FindPlace(id);
    absl::StatusOr<std::optional<Recipe>> recipe = std::nullopt;
    if (is_stored.ok() && !*is_stored && place.ok() && !place->has_value()) {
      recipe = FindRecipe(id);
    }
    // An error is found once more below.
    if (recipe.ok() && recipe->has_value() && !(*recipe)->inputs.empty() &&
        named.contains((*recipe)->inputs[0])) {
      made_from[(*recipe)->inputs[0]].push_back(id);
    } else {
      next.push_back(id);
    }
  }
  std::ranges::reverse(next);

  absl::flat_hash_set<ObjectId> proved;
  absl::flat_hash_set<ObjectId> done;
  auto verify = [&](const ObjectId &id) -> absl::StatusOr<bool> {
    Opened opened = {.objects = {},
                     .proved = proved,
                     .lost_hashes = lost_hashes,
                     .with_places = with_places};
    absl::Status status = Get(id, Care::kProve, {}, opened).status();
    RETURN_IF_ERROR(report(id, status));
    return status.ok();
  };
  while (!next.empty()) {
    ObjectId id = next.back();
    next.pop_back();
    if (!done.insert(id).second) continue;
    ASSIGN_OR_RETURN(bool is_whole, verify(id));
    std::vector<ObjectId> above = std::move(made_from[id]);
    if (is_whole) {
      next.insert(next.end(), above.rbegin(), above.rend());
      continue;
    }
    // Trying each again would read the damaged one as often.
    while (!above.empty()) {
      ObjectId lost = above.back();
      above.pop_back();
      if (!done.insert(lost).second) continue;
      RETURN_IF_ERROR(report(
          lost, absl::DataLossError(absl::StrCat("It is made from object ",
                                                 id.Hex(), ", which failed"))));
      for (const ObjectId &one : made_from[lost]) above.push_back(one);
    }
  }
  // A recipe that was damaged on the disk may make a circle, which has no first
  // one.
  for (const ObjectId &id : ids) {
    if (done.insert(id).second) RETURN_IF_ERROR(verify(id).status());
  }
  return absl::OkStatus();
}

absl::Status Store::Restore(const ObjectId &id) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                   MakeAgain(id, Care::kServe));
  ASSIGN_OR_RETURN(TreeHasher::Tree written, WriteNew(*bytes));
  if (written.id == id) return StoreNew(written);
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
  return WrongId(id, written.id,
                 recipe.has_value() ? SourceOf(*recipe) : "restored");
}

absl::Status Store::RemoveStored(const ObjectId &id) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rebuilt,
                   MakeAgain(id, Care::kProve));
  std::string path = PathOf(kObjects, id);
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> stored,
                   files_->Open(path, ReadFrom::kDisk));
  RETURN_IF_ERROR(CheckSame(*stored, *rebuilt));
  RETURN_IF_ERROR(bedrock::syscalls::unlinkat(directory_, path, 0));
  return SyncDirectory(directory_, DirectoryOf(kObjects, id));
}

}  // namespace refold
