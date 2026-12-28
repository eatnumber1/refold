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
#include <map>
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
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/memory/memory.h"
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
#include "refold/core/manifest.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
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
constexpr std::string_view kRoots = "roots";
constexpr std::string_view kFormer = "former";
constexpr std::string_view kTried = "tried";
constexpr std::string_view kNewNote = "new-note";
constexpr std::string_view kLimits = "limits";
// More than any that is of use.
constexpr uint64_t kMostLimits = 4096;
constexpr std::string_view kMarker = "refold-store";
// The number is that of the form of the whole store.
constexpr std::string_view kMarkerText = "refold store 4\n";
constexpr size_t kBlock = size_t{1} << 20;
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

absl::Status NoRoot(const ObjectId &id) {
  return absl::NotFoundError(absl::StrCat(
      "The store was not asked to keep object ", id.Hex(), " for itself"));
}

// Commit refuses it, so the store was changed by something else.
absl::Status IsCircle(const ObjectId &id) {
  return absl::DataLossError(
      absl::StrCat("The recipe of object ", id.Hex(), " needs that object"));
}

// The error of an input that lost some of its bytes. The size of one with
// hashes was checked when it was opened.
absl::Status ReadToItsEnd(const Bytes &input) {
  if (HasTree(input.size())) return absl::OkStatus();
  return ForEachBlock(input, [](uint64_t, std::span<const uint8_t>) {
    return absl::OkStatus();
  });
}

// Whether both make the object in the same way, whatever else they say of it.
bool IsSameWay(const Recipe &one, Recipe other) {
  other.proved_by = one.proved_by;
  other.input_sizes = one.input_sizes;
  return one == other;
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
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> written,
                   OpenFile(directory, name, ReadFrom::kDisk));
  return ReadWhole(
      *written, {.hash = hash.Digest()},
      [](uint64_t, std::span<const uint8_t>) { return absl::OkStatus(); });
}

absl::StatusOr<std::string> TextIn(const Bytes &bytes) {
  std::string text;
  RETURN_IF_ERROR(ForEachBlock(
      bytes, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        text.append(data.begin(), data.end());
        return absl::OkStatus();
      }));
  return text;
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
  if (version.size() > kMostVersionBytes) {
    return absl::InvalidArgumentError("The version of refold is too long");
  }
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
  for (std::string_view kind :
       {kObjects, kRecipes, kPlaces, kHashes, kRoots, kFormer, kTried}) {
    RETURN_IF_ERROR(MakeDirectory(directory, kind, "."));
  }
  RETURN_IF_ERROR(SyncDirectory(directory, ".."));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor of_files,
                   bedrock::syscalls::dup(directory));
  return std::unique_ptr<Store>(new Store(std::move(directory),
                                          std::move(of_files),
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

absl::Status Store::WriteNote(std::string_view kind, const ObjectId &id,
                              std::string_view text) {
  RETURN_IF_ERROR(WriteFile(directory_, kNewNote, TextBytes(std::string(text)),
                            [](std::span<const uint8_t>) {}));
  return NameNew(kNewNote, kind, id);
}

absl::Status Store::WriteHashes(const ObjectId &id, std::string_view hashes) {
  if (hashes.empty()) return absl::OkStatus();
  return WriteNote(kHashes, id, hashes);
}

absl::Status Store::WriteFormer(const Former &former) {
  if (former.has_bytes || former.recipe.has_value()) {
    return WriteNote(kFormer, former.object, EncodeFormer(former));
  }
  return Remove(kFormer, former.object);
}

absl::Status Store::Remove(std::string_view kind, const ObjectId &id) {
  absl::Status status =
      bedrock::syscalls::unlinkat(directory_, PathOf(kind, id), 0);
  if (bedrock::CarriedErrno(status) == ENOENT) return absl::OkStatus();
  RETURN_IF_ERROR(status);
  return SyncDirectory(directory_, DirectoryOf(kind, id));
}

absl::Status Store::WriteLostHashes(Hashes &lost) {
  absl::Status status = absl::OkStatus();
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
  RETURN_IF_ERROR(NoteNeedless(written.id));
  RETURN_IF_ERROR(StoreNew(written));
  if (absl::IsDataLoss(FindRecipe(written.id).status())) {
    RETURN_IF_ERROR(Remove(kRecipes, written.id));
  }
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
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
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

absl::Status Store::ListKind(std::string_view kind,
                             std::vector<ObjectId> &ids) const {
  ASSIGN_OR_RETURN(std::vector<std::string> starts, NamesIn(directory_, kind));
  for (const std::string &start : starts) {
    std::string path = absl::StrCat(kind, "/", start);
    ASSIGN_OR_RETURN(std::vector<std::string> ends, NamesIn(directory_, path));
    for (const std::string &end : ends) {
      std::optional<ObjectId> id = ObjectId::FromHex(absl::StrCat(start, end));
      if (!id.has_value() ||
          PathOf(kind, *id) != absl::StrCat(path, "/", end)) {
        return absl::DataLossError(absl::StrCat(
            "In the store is something that it did not make, in ", path));
      }
      ids.push_back(*id);
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<ObjectId>> Store::List() const {
  std::vector<ObjectId> ids;
  for (std::string_view kind : {kObjects, kRecipes, kPlaces}) {
    RETURN_IF_ERROR(ListKind(kind, ids));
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

absl::StatusOr<std::unique_ptr<const Bytes>> Store::OpenNamed(
    std::string_view kind, const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   files_.Open(PathOf(kind, id), care == Care::kProve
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
  absl::StatusOr<std::unique_ptr<const Bytes>> file = OpenNamed(kind, id, care);
  if (bedrock::CarriedErrno(file.status()) == ENOENT) return std::nullopt;
  RETURN_IF_ERROR(file.status());
  return TextIn(**file);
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

absl::StatusOr<std::unique_ptr<const Bytes>> Store::OpenLocated(
    const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::optional<Place> place, FindPlace(id, care));
  if (!place.has_value()) {
    return absl::NotFoundError(
        absl::StrCat("The store does not have object ", id.Hex()));
  }
  RETURN_IF_ERROR(CheckPlace(*place));
  // A path from the root on is opened from there. The check comes after each
  // time that it is, so what was opened is what was checked.
  return files_.Open(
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
      VerifyEach(order, Places::kNever, &lost,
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

absl::StatusOr<Store::Source> Store::FindSource(const ObjectId &id, Care care,
                                                const Recipes &before,
                                                Places places) const {
  absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
      OpenNamed(kObjects, id, care);
  if (bytes.ok()) {
    return Source{.bytes = *std::move(bytes),
                  .name = "its stored bytes are damaged"};
  }
  if (bedrock::CarriedErrno(bytes.status()) != ENOENT) return bytes.status();
  if (places == Places::kFirst) bytes = OpenLocated(id, care);
  // Whatever is wrong with the file, a recipe does without it.
  if (!bytes.ok()) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe,
                     FindRecipe(id, care, before));
    if (recipe.has_value()) {
      std::string name = SourceOf(*recipe);
      return Source{.recipe = std::move(recipe), .name = std::move(name)};
    }
    if (places == Places::kLast) bytes = OpenLocated(id, care);
  }
  RETURN_IF_ERROR(bytes.status());
  return Source{.bytes = *std::move(bytes),
                .name = "the file that was located is damaged"};
}

// For whom an object is opened.
struct Store::Reader {
  // The objects that it is opened for, each made from the next.
  std::vector<ObjectId> path;
  // Of the last of them.
  ReadOrder::Place &place;
};

// An input of an object that is given out. It is opened when it is first read,
// so that a read opens only what it needs, however many objects the whole one
// is made from. Any number of threads may read it at once.
class Store::LateInput : public Bytes {
 public:
  // It is opened at once if its `size` is 0, which may say that it is not
  // known.
  static absl::StatusOr<std::unique_ptr<const LateInput>> Create(
      const Store &store, const Reader &reader, const ObjectId &id,
      uint64_t size) {
    auto input = absl::WrapUnique(new LateInput(store, reader, id, size));
    if (size == 0) {
      ASSIGN_OR_RETURN(const Bytes *bytes, input->Opened());
      input->size_ = bytes->size();
    }
    return input;
  }

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  LateInput(const Store &store, const Reader &reader, const ObjectId &id,
            uint64_t size)
      : store_(store), reader_(reader), id_(id), size_(size) {}

  // Who waits here for another thread reads this object. ReadOrder knows of
  // that, so no two threads wait for each other.
  absl::StatusOr<const Bytes *absl_nonnull> Opened() const {
    absl::MutexLock lock(mutex_);
    if (bytes_ != nullptr) return bytes_.get();
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     store_.Serve(id_, &reader_));
    if (size_ != 0 && bytes->size() != size_) {
      // It may have lost some of its bytes.
      RETURN_IF_ERROR(ReadToItsEnd(*bytes));
      return absl::DataLossError(absl::StrCat("Object ", id_.Hex(), " has ",
                                              bytes->size(), " bytes, not ",
                                              size_, " as a recipe says"));
    }
    bytes_ = std::move(bytes);
    return bytes_.get();
  }

  const Store &store_;
  const Reader &reader_;
  const ObjectId id_;
  uint64_t size_;
  mutable absl::Mutex mutex_;
  mutable std::unique_ptr<const Bytes> bytes_ ABSL_GUARDED_BY(mutex_);
};

absl::Status Store::LateInput::ReadAt(uint64_t offset,
                                      std::span<uint8_t> out) const {
  ASSIGN_OR_RETURN(const Bytes *bytes, Opened());
  return bytes->ReadAt(offset, out);
}

// An object that is made by a recipe, and what it reads.
class Store::Served : public Bytes {
 public:
  // `place`, which must outlive it, is its own.
  static absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      const Store &store, const Recipe &recipe,
      const Reader *absl_nullable reader, ReadOrder::Place &place) {
    std::unique_ptr<Served> served(new Served(reader, recipe.object, place));
    std::vector<const Bytes *absl_nonnull> inputs;
    for (size_t i = 0; i < recipe.inputs.size(); ++i) {
      uint64_t size = i < recipe.input_sizes.size() ? recipe.input_sizes[i] : 0;
      ASSIGN_OR_RETURN(
          served->inputs_.emplace_back(),
          LateInput::Create(store, served->self_, recipe.inputs[i], size));
      inputs.push_back(served->inputs_.back().get());
    }
    ASSIGN_OR_RETURN(served->object_, store.MakeFrom(recipe, inputs));
    return served;
  }

  uint64_t size() const override { return object_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return object_->PartsFrom(offset, most);
  }

 private:
  // The path is copied, as an object that is kept (KeptObjects) may stay longer
  // than what it was opened for.
  Served(const Reader *absl_nullable reader, const ObjectId &id,
         ReadOrder::Place &place)
      : self_{
            .path = reader == nullptr ? std::vector<ObjectId>() : reader->path,
            .place = place} {
    self_.path.push_back(id);
  }

  // As its inputs see it.
  Reader self_;
  std::vector<std::unique_ptr<const LateInput>> inputs_;
  std::unique_ptr<const Bytes> object_;
};

absl::Status Store::Served::ReadAt(uint64_t offset,
                                   std::span<uint8_t> out) const {
  return object_->ReadAt(offset, out);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::Get(
    const ObjectId &id) const {
  return Serve(id, nullptr);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::Serve(
    const ObjectId &id, const Reader *absl_nullable reader) const {
  // One on the path may not be kept yet.
  if (reader != nullptr && absl::c_linear_search(reader->path, id)) {
    return IsCircle(id);
  }
  if (std::unique_ptr<KeptObjects::Lent> kept =
          kept_.Find(id, /*is_checked=*/true)) {
    if (reader == nullptr) return kept;
    // It was opened on another path.
    ReadOrder::Edge edge = order_.Add(reader->place, *kept->place());
    if (!edge) return IsCircle(id);
    kept->Hold(std::move(edge));
    return kept;
  }
  ASSIGN_OR_RETURN(Source source,
                   FindSource(id, Care::kServe, {}, Places::kFirst));
  if (!source.recipe.has_value()) {
    return Checked(id, std::move(source.bytes), std::move(source.name));
  }
  ASSIGN_OR_RETURN(const Function *function, FunctionOf(*source.recipe));
  // They go in the opposite order.
  auto place = std::make_unique<ReadOrder::Place>();
  std::unique_ptr<const Bytes> bytes;
  ReadOrder::Edge edge;
  if (reader != nullptr) edge = order_.Add(reader->place, *place);
  ASSIGN_OR_RETURN(bytes, Served::Open(*this, *source.recipe, reader, *place));
  ASSIGN_OR_RETURN(bytes,
                   Checked(id, std::move(bytes), std::move(source.name)));
  std::unique_ptr<KeptObjects::Lent> kept =
      kept_.Keep(id, /*is_checked=*/true, function->keeps_work(),
                 std::move(bytes), std::move(place));
  kept->Hold(std::move(edge));
  return kept;
}

absl::StatusOr<const Bytes *absl_nonnull> Store::Prove(const ObjectId &id,
                                                       const Recipes &before,
                                                       Opened &opened) const {
  for (const Opened *at = &opened; at != nullptr; at = at->above) {
    auto known = at->objects.find(id);
    if (known == at->objects.end()) continue;
    if (known->second == nullptr) return IsCircle(id);
    if (at == &opened) return known->second;
  }
  opened.objects[id] = nullptr;
  auto own = [&](std::unique_ptr<const Bytes> bytes) {
    const Bytes *owned = &opened.owned.Add(std::move(bytes));
    opened.objects[id] = owned;
    return owned;
  };
  // Only one that is made of what this call has proved: the id was found right
  // in one.
  if (opened.proved.contains(id)) {
    std::unique_ptr<const Bytes> kept = kept_.Find(id, /*is_checked=*/false);
    if (kept != nullptr) return own(std::move(kept));
  }
  ASSIGN_OR_RETURN(Source source,
                   FindSource(id, Care::kProve, before, opened.places));
  // What an object that is kept is made from.
  Opened of_kept = {.objects = {},
                    .above = &opened,
                    .proved = opened.proved,
                    .lost_hashes = opened.lost_hashes,
                    .places = opened.places};
  bool keeps_work = false;
  std::unique_ptr<const Bytes> bytes = std::move(source.bytes);
  if (source.recipe.has_value()) {
    ASSIGN_OR_RETURN(const Function *function, FunctionOf(*source.recipe));
    keeps_work = function->keeps_work();
    ASSIGN_OR_RETURN(
        bytes, Make(*source.recipe, before, keeps_work ? of_kept : opened));
  }
  if (!opened.proved.contains(id)) {
    ASSIGN_OR_RETURN(std::string hashes, HashesOf(*bytes, id, source.name));
    if (opened.lost_hashes != nullptr) {
      absl::StatusOr<std::optional<std::string>> kept =
          ReadNamed(kHashes, id, Care::kProve);
      if (!kept.ok() || kept->value_or("") != hashes) {
        (*opened.lost_hashes)[id] = std::move(hashes);
      }
    }
    opened.proved.insert(id);
  }
  if (!keeps_work) return own(std::move(bytes));
  return own(kept_.Keep(
      id, /*is_checked=*/false, /*stays=*/true,
      OpenedObjects::Join(std::move(bytes), std::move(of_kept.owned))));
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::Checked(
    const ObjectId &id, std::unique_ptr<const Bytes> bytes,
    std::string source) const {
  uint64_t size = bytes->size();
  // Nothing would ever be read of it.
  if (size == 0) RETURN_IF_ERROR(HashesOf(*bytes, id, source).status());
  auto open = [&]() -> absl::StatusOr<PartChecker> {
    std::unique_ptr<const Bytes> hashes;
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
  return absl::UnimplementedError(absl::StrCat(
      "Object ", recipe.object.Hex(), " needs a function that this refold (",
      version_, ") does not have: version ", recipe.version, " of ",
      recipe.function, ". Refold ", recipe.proved_by, " has it"));
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::MakeFrom(
    const Recipe &recipe, Inputs inputs) const {
  ASSIGN_OR_RETURN(const Function *function, FunctionOf(recipe));
  absl::StatusOr<std::unique_ptr<const Bytes>> opened =
      function->Open(recipe.parameters, inputs);
  if (!opened.ok() || (*opened)->size() != recipe.size) {
    // An input that lost some of its bytes may be why.
    for (const Bytes *input : inputs) RETURN_IF_ERROR(ReadToItsEnd(*input));
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> made, std::move(opened));
  if (made->size() != recipe.size) {
    return absl::DataLossError(absl::StrCat(
        "Object ", recipe.object.Hex(), " was made with ", made->size(),
        " bytes, not ", recipe.size, ": ", SourceOf(recipe)));
  }
  return made;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::Make(const Recipe &recipe,
                                                         const Recipes &before,
                                                         Opened &opened) const {
  std::vector<const Bytes *absl_nonnull> inputs;
  for (const ObjectId &input : recipe.inputs) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Prove(input, before, opened));
  }
  return MakeFrom(recipe, inputs);
}

absl::StatusOr<Recipe> Store::NeedRecipe(const ObjectId &id, Care care) const {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id, care, {}));
  if (recipe.has_value()) return *std::move(recipe);
  return absl::FailedPreconditionError(
      absl::StrCat("Object ", id.Hex(), " has no recipe"));
}

absl::StatusOr<std::unique_ptr<const Bytes>> Store::ProveRecipe(
    const ObjectId &id, absl::flat_hash_set<ObjectId> &proved,
    Places places) const {
  ASSIGN_OR_RETURN(Recipe recipe, NeedRecipe(id, Care::kProve));
  // Marked as being opened, so that nothing on the way is read from its bytes.
  Opened opened = {
      .objects = {{id, nullptr}}, .proved = proved, .places = places};
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> made, Make(recipe, {}, opened));
  RETURN_IF_ERROR(HashesOf(*made, id, SourceOf(recipe)).status());
  return OpenedObjects::Join(std::move(made), std::move(opened.owned));
}

absl::StatusOr<Store::Proof> Store::Check(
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
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> rebuilt,
                   Make(recipe, before, opened));
  std::vector<uint64_t> input_sizes;
  for (const ObjectId &input : recipe.inputs) {
    input_sizes.push_back(opened.objects.at(input)->size());
  }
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
  absl::StatusOr<const Bytes *absl_nonnull> known =
      Prove(recipe.object, {}, old);
  if (!absl::IsNotFound(known.status())) {
    RETURN_IF_ERROR(known.status());
    RETURN_IF_ERROR(CheckSame(**known, *rebuilt));
  }
  ASSIGN_OR_RETURN(const Function *function, FunctionOf(recipe));
  if (function->keeps_work()) {
    kept_.Keep(
        recipe.object, /*is_checked=*/false, /*stays=*/true,
        OpenedObjects::Join(std::move(rebuilt), std::move(opened.owned)));
  }
  proved.insert(recipe.object);
  return Proof{.hashes = std::move(hashes),
               .input_sizes = std::move(input_sizes),
               .was_lost = !known.ok()};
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
  std::vector<Proof> proofs;
  absl::flat_hash_set<ObjectId> proved;
  for (Conversion conversion : plan) {
    conversion.recipe.proved_by = version_;
    if (EncodeRecipe(conversion.recipe).size() > kMostRecipeBytes) {
      return absl::InvalidArgumentError(
          absl::StrCat("The new recipe of object ",
                       conversion.recipe.object.Hex(), " is too long"));
    }
    if (checked.contains(conversion.recipe.object)) {
      return absl::InvalidArgumentError(absl::StrCat(
          "A plan has two recipes of object ", conversion.recipe.object.Hex()));
    }
    ASSIGN_OR_RETURN(proofs.emplace_back(), Check(conversion, checked, proved));
    conversion.recipe.input_sizes = proofs.back().input_sizes;
    checked.emplace(conversion.recipe.object, conversion.recipe);
  }
  for (size_t i = 0; i < plan.size(); ++i) {
    const ObjectId &id = plan[i].recipe.object;
    ASSIGN_OR_RETURN(bool would_need, WouldNeedFiles(checked[id]));
    if (would_need) continue;
    // Better deep than lost.
    if (!proofs[i].was_lost) {
      ASSIGN_OR_RETURN(bool is_too_deep, WouldBeTooDeep(checked[id]));
      if (is_too_deep) continue;
    }
    RETURN_IF_ERROR(WriteHashes(id, proofs[i].hashes));
    RETURN_IF_ERROR(NoteFormer(checked[id]));
    RETURN_IF_ERROR(WriteRecipe(checked[id]));
  }
  return absl::OkStatus();
}

absl::Status Store::Verify(const ObjectId &id) {
  absl::Status found = absl::OkStatus();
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
  return VerifyEach(ids, Places::kFirst, &lost,
                    [&](const ObjectId &id, absl::Status status) {
                      status.Update(WriteLostHashes(lost));
                      return report(id, status);
                    });
}

absl::Status Store::VerifyEach(
    std::span<const ObjectId> ids, Places places,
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
    if (places != Places::kNever) place = FindPlace(id);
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
                     .places = places};
    absl::Status status = Prove(id, {}, opened).status();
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
  ASSIGN_OR_RETURN(Recipe recipe, NeedRecipe(id, Care::kServe));
  // It counts as being opened, so nothing on the way is read from its bytes.
  ReadOrder::Place place;
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                   Served::Open(*this, recipe, nullptr, place));
  ASSIGN_OR_RETURN(TreeHasher::Tree written, WriteNew(*bytes));
  if (written.id == id) {
    RETURN_IF_ERROR(StoreNew(written));
    // They were asked for now, so Free leaves them.
    ASSIGN_OR_RETURN(std::optional<Former> former, FindFormer(id));
    if (!former.has_value()) return absl::OkStatus();
    former->has_bytes = false;
    return WriteFormer(*former);
  }
  return WrongId(id, written.id, SourceOf(recipe));
}

absl::Status Store::RemoveStored(const ObjectId &id) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  absl::flat_hash_set<ObjectId> proved;
  RETURN_IF_ERROR(CompareStored(id, proved, Places::kFirst));
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> normal, NeededByNormal());
  ASSIGN_OR_RETURN(bool is_only_fast_form, IsOnlyFastForm(id, normal));
  if (is_only_fast_form) {
    return absl::FailedPreconditionError(
        absl::StrCat("Without its bytes, object ", id.Hex(),
                     " takes any time to read, and a normal root needs it"));
  }
  return Remove(kObjects, id);
}

absl::Status Store::CompareStored(const ObjectId &id,
                                  absl::flat_hash_set<ObjectId> &proved,
                                  Places places) const {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> rebuilt,
                   ProveRecipe(id, proved, places));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> stored,
                   files_.Open(PathOf(kObjects, id), ReadFrom::kDisk));
  return CheckSame(*stored, *rebuilt);
}

absl::Status Store::AddRoot(const ObjectId &id, bool is_manifest,
                            std::optional<Mode> mode) {
  ASSIGN_OR_RETURN(bool is_there, IsStored(id));
  if (!is_there) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
    ASSIGN_OR_RETURN(std::optional<Place> place, FindPlace(id));
    if (!recipe.has_value() && !place.has_value()) {
      return absl::NotFoundError(
          absl::StrCat("The store does not have object ", id.Hex()));
    }
  }
  ASSIGN_OR_RETURN(std::optional<Root> known, FindRoot(id));
  Root root = {.object = id,
               .is_manifest = is_manifest,
               .mode = mode.value_or(Mode::kNormal)};
  if (known.has_value()) {
    root.is_manifest = is_manifest || known->is_manifest;
    if (!mode.has_value() || known->mode == Mode::kNormal) {
      root.mode = known->mode;
    }
  }
  // Even if it is known: a run that was stopped may have written it and not
  // waited until it was on the disk.
  return WriteNote(kRoots, id, EncodeRoot(root));
}

absl::Status Store::RemoveRoot(const ObjectId &id) {
  ASSIGN_OR_RETURN(std::optional<Root> root, FindRoot(id));
  return root.has_value() ? Remove(kRoots, id) : NoRoot(id);
}

absl::StatusOr<Mode> Store::ModeOf(const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<Root> root, FindRoot(id));
  if (!root.has_value()) return NoRoot(id);
  return root->mode;
}
absl::Status Store::SetMode(const ObjectId &id, Mode mode) {
  ASSIGN_OR_RETURN(std::optional<Root> root, FindRoot(id));
  if (!root.has_value()) return NoRoot(id);
  root->mode = mode;
  return WriteNote(kRoots, id, EncodeRoot(*root));
}

absl::StatusOr<std::string> Store::ReadLimitsFile() const {
  absl::StatusOr<std::unique_ptr<const Bytes>> file =
      OpenFile(directory_, kLimits);
  if (bedrock::CarriedErrno(file.status()) == ENOENT) return "";
  RETURN_IF_ERROR(file.status());
  if ((*file)->size() > kMostLimits) {
    return absl::FailedPreconditionError(
        absl::StrCat("The file ", kLimits, " of the store is too long"));
  }
  return TextIn(**file);
}
absl::Status Store::WriteLimitsFile(std::string_view text) {
  RETURN_IF_ERROR(WriteFile(directory_, kNewNote, TextBytes(std::string(text)),
                            [](std::span<const uint8_t>) {}));
  RETURN_IF_ERROR(bedrock::syscalls::renameat2(directory_, kNewNote, directory_,
                                               kLimits, 0));
  return SyncDirectory(directory_, ".");
}

absl::StatusOr<std::optional<Root>> Store::FindRoot(const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<std::string> text,
                   ReadNamed(kRoots, id, Care::kServe));
  if (!text.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(Root root, DecodeRoot(*text));
  if (root.object == id) return root;
  return absl::DataLossError(absl::StrCat("The root of object ", id.Hex(),
                                          " is that of ", root.object.Hex()));
}

absl::StatusOr<uint64_t> Store::SizeOf(std::string_view kind,
                                       const ObjectId &id) const {
  absl::StatusOr<struct stat> stat =
      bedrock::syscalls::fstatat(directory_, PathOf(kind, id), 0);
  if (stat.ok()) return static_cast<uint64_t>(stat->st_size);
  RETURN_IF_ERROR(bedrock::OkIfErrno(stat.status(), ENOENT));
  return 0;
}

absl::StatusOr<uint64_t> Store::RestoredBytes(const ObjectId &id) const {
  ASSIGN_OR_RETURN(uint64_t recipe, SizeOf(kRecipes, id));
  if (recipe == 0) return 0;
  ASSIGN_OR_RETURN(std::optional<Former> former, FindFormer(id));
  if (former.has_value() && former->has_bytes) return 0;
  return SizeOf(kObjects, id);
}

absl::StatusOr<uint64_t> Store::BytesFor(const ObjectId &id) const {
  ASSIGN_OR_RETURN(uint64_t recipe, SizeOf(kRecipes, id));
  ASSIGN_OR_RETURN(uint64_t hashes, SizeOf(kHashes, id));
  ASSIGN_OR_RETURN(uint64_t bytes,
                   recipe == 0 ? SizeOf(kObjects, id) : RestoredBytes(id));
  return bytes == 0 && recipe == 0 ? 0 : bytes + recipe + hashes;
}

absl::StatusOr<Tried> Store::FindTried(const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<std::string> text,
                   ReadNamed(kTried, id, Care::kServe));
  Tried none = {.object = id, .candidates = {}};
  if (!text.has_value()) return none;
  absl::StatusOr<Tried> tried = DecodeTried(*text);
  return tried.ok() && tried->object == id ? *tried : none;
}

absl::Status Store::NoteTried(const ObjectId &id, const std::string &candidate,
                              uint32_t number) {
  ASSIGN_OR_RETURN(Tried tried, FindTried(id));
  tried.candidates[candidate] = number;
  return WriteNote(kTried, id, EncodeTried(tried));
}

absl::Status Store::Undo(const ObjectId &id) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  ASSIGN_OR_RETURN(std::optional<Former> former, FindFormer(id));
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  if (former.has_value() && former->has_bytes && is_stored) {
    return KeepOnlyBytes(id);
  }
  if (!former.has_value() || !former->recipe.has_value()) {
    return absl::FailedPreconditionError(
        absl::StrCat("The store has no former form of object ", id.Hex()));
  }
  Conversion conversion = {.recipe = *former->recipe, .original = nullptr};
  RETURN_IF_ERROR(Commit(std::span(&conversion, 1)));
  ASSIGN_OR_RETURN(std::optional<Recipe> now, FindRecipe(id));
  if (now.has_value() && now->proved_by == version_ &&
      IsSameWay(conversion.recipe, *now)) {
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(absl::StrCat(
      "The former form of object ", id.Hex(),
      " needs a file outside the store or is of the deep archive, and the "
      "present one is not so"));
}

absl::Status Store::KeepOnlyBytes(const ObjectId &id) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> stored,
                   OpenNamed(kObjects, id, Care::kProve));
  RETURN_IF_ERROR(
      HashesOf(*stored, id, "its stored bytes are damaged").status());
  RETURN_IF_ERROR(Remove(kRecipes, id));
  // A run that was stopped may have removed it, and not waited until it was
  // gone.
  RETURN_IF_ERROR(bedrock::OkIfErrno(
      SyncDirectory(directory_, DirectoryOf(kRecipes, id)), ENOENT));
  // The note is last: without the recipe, it says no more than that there was
  // one.
  return Remove(kFormer, id);
}

absl::StatusOr<std::optional<Former>> Store::FindFormer(
    const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<std::string> text,
                   ReadNamed(kFormer, id, Care::kServe));
  if (!text.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(Former former, DecodeFormer(*text));
  if (former.object == id) return former;
  return absl::DataLossError(absl::StrCat("The former form of object ",
                                          id.Hex(), " is that of ",
                                          former.object.Hex()));
}

absl::StatusOr<std::vector<Root>> Store::Roots() const {
  std::vector<ObjectId> ids;
  RETURN_IF_ERROR(ListKind(kRoots, ids));
  absl::c_sort(ids);
  std::vector<Root> roots;
  for (const ObjectId &id : ids) {
    ASSIGN_OR_RETURN(std::optional<Root> root, FindRoot(id));
    if (root.has_value()) roots.push_back(*root);
  }
  return roots;
}

absl::Status Store::AddNeeded(std::vector<ObjectId> next,
                              absl::flat_hash_set<ObjectId> &needed) const {
  while (!next.empty()) {
    ObjectId id = next.back();
    next.pop_back();
    if (!needed.insert(id).second) continue;
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
    if (recipe.has_value())
      absl::c_copy(recipe->inputs, std::back_inserter(next));
  }
  return absl::OkStatus();
}

absl::Status Store::AddAskedFor(const Root &root,
                                std::vector<ObjectId> &ids) const {
  ids.push_back(root.object);
  if (!root.is_manifest) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, Get(root.object));
  ASSIGN_OR_RETURN(std::unique_ptr<Manifest> manifest,
                   Manifest::Open(std::move(bytes)));
  RETURN_IF_ERROR(manifest->CheckWhole());
  for (uint64_t inode = 1; inode <= manifest->inodes(); ++inode) {
    ASSIGN_OR_RETURN(Manifest::Found found, manifest->Get(inode));
    if (found.inode.content.has_value()) ids.push_back(*found.inode.content);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<ObjectId>> Store::AskedFor() const {
  std::vector<ObjectId> first;
  ASSIGN_OR_RETURN(std::vector<Root> roots, Roots());
  for (const Root &root : roots) RETURN_IF_ERROR(AddAskedFor(root, first));
  return first;
}

absl::StatusOr<std::vector<ObjectId>> Store::AskedForNormal(
    const Modes &instead) const {
  std::vector<ObjectId> first;
  ASSIGN_OR_RETURN(std::vector<Root> roots, Roots());
  for (const Root &root : roots) {
    auto other = instead.find(root.object);
    Mode mode = other != instead.end() ? other->second : root.mode;
    if (mode == Mode::kNormal) RETURN_IF_ERROR(AddAskedFor(root, first));
  }
  return first;
}

absl::StatusOr<std::vector<ObjectId>> Store::AskedForBy(
    const ObjectId &root) const {
  ASSIGN_OR_RETURN(std::optional<Root> found, FindRoot(root));
  if (!found.has_value()) return NoRoot(root);
  std::vector<ObjectId> first;
  RETURN_IF_ERROR(AddAskedFor(*found, first));
  return first;
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> Store::Needed() const {
  ASSIGN_OR_RETURN(std::vector<ObjectId> first, AskedFor());
  absl::flat_hash_set<ObjectId> needed;
  RETURN_IF_ERROR(AddNeeded(std::move(first), needed));
  return needed;
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> Store::NeededByNormal() const {
  ASSIGN_OR_RETURN(std::vector<ObjectId> first, AskedForNormal());
  absl::flat_hash_set<ObjectId> needed;
  RETURN_IF_ERROR(AddNeeded(std::move(first), needed));
  return needed;
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> Store::OutsideFilesOf(
    const std::vector<ObjectId> &inputs) const {
  absl::flat_hash_set<ObjectId> outside;
  absl::flat_hash_set<ObjectId> seen;
  std::vector<ObjectId> next = inputs;
  while (!next.empty()) {
    ObjectId id = next.back();
    next.pop_back();
    if (!seen.insert(id).second) continue;
    ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
    if (is_stored) continue;
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
    if (recipe.has_value()) {
      absl::c_copy(recipe->inputs, std::back_inserter(next));
    } else {
      outside.insert(id);
    }
  }
  return outside;
}

absl::Status Store::NoteNeedless(const ObjectId &id) {
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  if (is_stored) return absl::OkStatus();
  // The object is about to be stored, and an error here must not keep it from
  // that: its bytes take room for good then, and nothing is lost.
  absl::StatusOr<std::optional<Recipe>> recipe = FindRecipe(id);
  bedrock::LogIfFailed(recipe, "Stored bytes stay beside a recipe");
  if (!recipe.ok() || !recipe->has_value()) return absl::OkStatus();
  absl::StatusOr<absl::flat_hash_set<ObjectId>> outside =
      OutsideFilesOf((*recipe)->inputs);
  bedrock::LogIfFailed(outside, "Stored bytes stay beside a recipe");
  absl::StatusOr<std::optional<Former>> former = FindFormer(id);
  if (!former.ok()) {
    bedrock::LogIfFailed(former, "Stored bytes stay beside a recipe");
    return absl::OkStatus();
  }
  // An older note may say of other bytes that they are needless.
  return WriteFormer(
      {.object = id,
       .has_bytes = outside.ok() && outside->empty(),
       .recipe = former->has_value() ? (*former)->recipe : std::nullopt});
}

absl::StatusOr<bool> Store::WouldNeedFiles(const Recipe &recipe) const {
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> outside,
                   OutsideFilesOf(recipe.inputs));
  if (outside.empty()) return false;
  ASSIGN_OR_RETURN(bool is_stored, IsStored(recipe.object));
  if (is_stored) return true;
  ASSIGN_OR_RETURN(std::optional<Recipe> old, FindRecipe(recipe.object));
  // Without either it is lost, or a file outside itself.
  if (!old.has_value()) return false;
  // If it needs one already, that may be gone, and the new one is as good.
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> before,
                   OutsideFilesOf(old->inputs));
  return before.empty();
}

absl::StatusOr<bool> Store::IsDeep(const Recipe &recipe) const {
  absl::flat_hash_set<ObjectId> seen;
  std::vector<Recipe> next = {recipe};
  while (!next.empty()) {
    Recipe one = std::move(next.back());
    next.pop_back();
    // One that is not known makes nothing, so nobody waits for it.
    absl::StatusOr<const Function *> function = FunctionOf(one);
    if (function.ok() && (*function)->is_deep()) return true;
    for (const ObjectId &input : one.inputs) {
      if (!seen.insert(input).second) continue;
      ASSIGN_OR_RETURN(bool is_stored, IsStored(input));
      if (is_stored) continue;
      ASSIGN_OR_RETURN(std::optional<Recipe> below, FindRecipe(input));
      if (below.has_value()) next.push_back(*std::move(below));
    }
  }
  return false;
}

absl::StatusOr<bool> Store::IsDeep(const ObjectId &id) const {
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  if (is_stored) return false;
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
  if (!recipe.has_value()) return false;
  return IsDeep(*recipe);
}

absl::StatusOr<bool> Store::IsMadeDeep(const ObjectId &id) const {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
  if (!recipe.has_value()) return false;
  absl::StatusOr<const Function *> function = FunctionOf(*recipe);
  return function.ok() && (*function)->is_deep();
}

absl::StatusOr<bool> Store::WouldBeTooDeep(const Recipe &recipe) const {
  ASSIGN_OR_RETURN(bool is_deep, IsDeep(recipe));
  if (!is_deep) return false;
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> normal, NeededByNormal());
  if (!normal.contains(recipe.object)) return false;
  ASSIGN_OR_RETURN(bool was_deep, IsDeep(recipe.object));
  return !was_deep;
}

absl::StatusOr<bool> Store::IsOnlyFastForm(
    const ObjectId &id, const absl::flat_hash_set<ObjectId> &normal) const {
  if (!normal.contains(id)) return false;
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  if (!is_stored) return false;
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
  if (!recipe.has_value()) return false;
  return IsDeep(*recipe);
}

absl::Status Store::NoteFormer(const Recipe &recipe) {
  const ObjectId &id = recipe.object;
  absl::StatusOr<std::optional<Recipe>> old = FindRecipe(id);
  if (absl::IsDataLoss(old.status())) {
    // Nothing is left of it. Whether its bytes were asked for is not known, so
    // they stay.
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(old.status());
  if (old->has_value() && IsSameWay(recipe, **old)) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  absl::StatusOr<std::optional<Former>> before = FindFormer(id);
  // The new one takes the place of a damaged one.
  if (!absl::IsDataLoss(before.status())) RETURN_IF_ERROR(before.status());
  bool had_bytes = before.ok() && before->has_value() && (*before)->has_bytes;
  // The one before is all that is left of it until the new one is written: Free
  // may have been stopped while it removed the object, and that was then asked
  // for once more.
  if (!old->has_value() && !is_stored && before.ok() && before->has_value()) {
    old = (*before)->recipe;
  } else if (old->has_value() && before.ok() && before->has_value() &&
             (*before)->recipe.has_value()) {
    // If the present recipe lacks something, the one before it may not. That is
    // so where Free was stopped while it removed what nobody had asked for.
    ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> outside,
                     OutsideFilesOf((*old)->inputs));
    for (const ObjectId &file : outside) {
      ASSIGN_OR_RETURN(std::optional<Place> place, FindGoodPlace(file));
      if (!place.has_value()) old = (*before)->recipe;
    }
  }
  return WriteFormer(
      {.object = id,
       .has_bytes = had_bytes || (is_stored && !old->has_value()),
       .recipe = *std::move(old)});
}

absl::StatusOr<std::vector<Store::Spare>> Store::FindSpare() const {
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> needed, Needed());
  return FindSpare(needed);
}

absl::StatusOr<std::vector<Store::Spare>> Store::FindSpare(
    const absl::flat_hash_set<ObjectId> &needed) const {
  std::vector<Spare> spares;
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> normal, NeededByNormal());
  ASSIGN_OR_RETURN(std::vector<ObjectId> ids, List());
  for (const ObjectId &id : ids) {
    Spare spare = {.id = id, .is_needed = needed.contains(id)};
    absl::StatusOr<struct stat> stat =
        bedrock::syscalls::fstatat(directory_, PathOf(kObjects, id), 0);
    RETURN_IF_ERROR(bedrock::OkIfErrno(stat.status(), ENOENT));
    bool has_bytes = stat.ok();
    if (has_bytes) spare.size = static_cast<uint64_t>(stat->st_size);
    if (spare.is_needed) {
      if (!has_bytes) continue;
      ASSIGN_OR_RETURN(std::optional<Former> former, FindFormer(id));
      ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
      if (!former.has_value() || !former->has_bytes || !recipe.has_value()) {
        continue;
      }
      // What the recipe needs may have changed since the note, when nobody had
      // asked for the object and Free was stopped while it removed that.
      ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> outside,
                       OutsideFilesOf(recipe->inputs));
      if (!outside.empty()) continue;
      ASSIGN_OR_RETURN(bool is_only_fast_form, IsOnlyFastForm(id, normal));
      if (is_only_fast_form) continue;
    }
    spares.push_back(spare);
  }
  return spares;
}

absl::Status Store::ProveWithoutFormer(
    const ObjectId &id, absl::flat_hash_set<ObjectId> &proved) const {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
  ASSIGN_OR_RETURN(bool is_stored, IsStored(id));
  if (is_stored && recipe.has_value()) {
    return CompareStored(id, proved, Places::kLast);
  }
  if (is_stored) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> stored,
                     OpenNamed(kObjects, id, Care::kProve));
    return HashesOf(*stored, id, "its stored bytes are damaged").status();
  }
  return ProveRecipe(id, proved, Places::kLast).status();
}

absl::Status Store::Free(absl::FunctionRef<absl::Status(
                             const Spare &spare, const absl::Status &status)>
                             report) {
  kept_.Clear();
  absl::Cleanup clear = [&] { kept_.Clear(); };
  // A run that took a mark away and was stopped did not wait until it was gone.
  // It must not come back once what it is of has been removed.
  ASSIGN_OR_RETURN(std::vector<std::string> starts,
                   NamesIn(directory_, kRoots));
  for (const std::string &start : starts) {
    RETURN_IF_ERROR(
        SyncDirectory(directory_, absl::StrCat(kRoots, "/", start)));
  }
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> needed, Needed());
  std::vector<ObjectId> ids;
  RETURN_IF_ERROR(ListKind(kFormer, ids));
  // By the first input, so that what several are made from is made once.
  std::vector<std::pair<ObjectId, ObjectId>> noted;
  for (const ObjectId &id : ids) {
    // An error is found once more below, if the object is needed.
    absl::StatusOr<std::optional<Recipe>> recipe = FindRecipe(id);
    ObjectId input;
    if (recipe.ok() && recipe->has_value() && !(*recipe)->inputs.empty()) {
      input = (*recipe)->inputs[0];
    }
    noted.emplace_back(input, id);
  }
  absl::c_sort(noted);

  absl::flat_hash_set<ObjectId> proved;
  absl::flat_hash_set<ObjectId> may_go;
  absl::flat_hash_set<ObjectId> done;
  // What a failed one needs may have former forms too.
  for (bool is_more = true; is_more;) {
    is_more = false;
    for (const auto &[input, id] : noted) {
      if (!needed.contains(id) || !done.insert(id).second) continue;
      is_more = true;
      absl::Status status = ProveWithoutFormer(id, proved);
      if (status.ok()) {
        may_go.insert(id);
        continue;
      }
      ASSIGN_OR_RETURN(std::optional<Former> former, FindFormer(id));
      if (former.has_value() && former->recipe.has_value()) {
        RETURN_IF_ERROR(AddNeeded(former->recipe->inputs, needed));
      }
      RETURN_IF_ERROR(report({.id = id, .is_needed = true}, status));
    }
  }
  kept_.Clear();
  RETURN_IF_ERROR(CheckClosed(needed));

  ASSIGN_OR_RETURN(std::vector<Spare> spares, FindSpare(needed));
  for (const Spare &spare : spares) {
    if (spare.is_needed) {
      if (!may_go.contains(spare.id)) continue;
      RETURN_IF_ERROR(Remove(kObjects, spare.id));
    } else {
      for (std::string_view kind :
           {kTried, kFormer, kRecipes, kPlaces, kObjects, kHashes}) {
        RETURN_IF_ERROR(Remove(kind, spare.id));
      }
    }
    RETURN_IF_ERROR(report(spare, absl::OkStatus()));
  }
  // Last, as they say whose bytes are to go. Those of a normal root's object
  // may go once it has another recipe, or is of the deep archive again.
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> normal, NeededByNormal());
  for (const ObjectId &id : may_go) {
    ASSIGN_OR_RETURN(bool is_only_fast_form, IsOnlyFastForm(id, normal));
    if (is_only_fast_form) continue;
    RETURN_IF_ERROR(Remove(kFormer, id));
  }
  return absl::OkStatus();
}

absl::Status Store::CheckClosed(
    const absl::flat_hash_set<ObjectId> &needed) const {
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for, AskedFor());
  if (!absl::c_all_of(
          asked_for, [&](const ObjectId &id) { return needed.contains(id); })) {
    return absl::InternalError("What was asked for would be removed");
  }
  for (const ObjectId &id : needed) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
    if (recipe.has_value() &&
        !absl::c_all_of(recipe->inputs, [&](const ObjectId &input) {
          return needed.contains(input);
        })) {
      return absl::InternalError(
          absl::StrCat("What object ", id.Hex(), " is made from would go"));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::map<std::pair<std::string, uint32_t>, uint64_t>>
Store::FunctionsInUse() const {
  ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> needed, Needed());
  std::map<std::pair<std::string, uint32_t>, uint64_t> uses;
  for (const ObjectId &id : needed) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, FindRecipe(id));
    if (recipe.has_value()) ++uses[{recipe->function, recipe->version}];
  }
  return uses;
}

bool Store::Knows(std::string_view function, uint32_t version) const {
  return absl::c_any_of(functions_, [&](const auto &candidate) {
    return candidate->name() == function && candidate->version() == version;
  });
}

}  // namespace refold
