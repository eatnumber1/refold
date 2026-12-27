// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/store.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"
#include "refold/core/pieces.h"
#include "refold/core/reach.h"
#include "refold/core/recipe.h"
#include "refold/file_bytes.h"
#include "refold/file_lock.h"
#include "refold/hash.h"

namespace refold {
namespace {

constexpr std::string_view kObjects = "objects";
constexpr std::string_view kRecipes = "recipes";
constexpr std::string_view kNew = "new";
constexpr size_t kBlock = size_t{1} << 20;
constexpr mode_t kDirectoryMode = 0777;
constexpr mode_t kFileMode = 0444;

std::string DirectoryOf(std::string_view kind, const ObjectId &id) {
  return absl::StrCat(kind, "/", id.Hex().substr(0, 2));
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

// Calls `visit(offset, data)` for all of `bytes` in their order.
template <typename Visit>
absl::Status ForEachBlock(const Bytes &bytes, Visit visit) {
  std::vector<uint8_t> block(kBlock);
  for (uint64_t offset = 0; offset < bytes.size();) {
    std::span<uint8_t> data = std::span(block).first(static_cast<size_t>(
        std::min<uint64_t>(block.size(), bytes.size() - offset)));
    RETURN_IF_ERROR(bytes.ReadAt(offset, data));
    RETURN_IF_ERROR(visit(offset, std::span<const uint8_t>(data)));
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

absl::Status CheckId(const Bytes &bytes, const ObjectId &id) {
  ASSIGN_OR_RETURN(ObjectId found, IdOf(bytes));
  if (found == id) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat("The bytes of object ", id.Hex(),
                                          " are those of ", found.Hex()));
}

absl::Status CheckSame(const Bytes &original, const Bytes &rebuilt) {
  std::vector<uint8_t> room(2 * kBlock);
  Comparison comparison = Compare(original, rebuilt, room);
  if (comparison.same.has_value()) return absl::OkStatus();
  RETURN_IF_ERROR(comparison.original);
  return comparison.rebuilt;
}

class TextBytes : public Bytes {
 public:
  explicit TextBytes(std::string text) : text_(std::move(text)) {}
  uint64_t size() const override { return text_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    absl::c_copy(
        bedrock::BlobOf(text_).subspan(static_cast<size_t>(offset), out.size()),
        out.begin());
    return absl::OkStatus();
  }

 private:
  std::string text_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<Store>> Store::Open(const std::string &path,
                                                   Functions functions) {
  RETURN_IF_ERROR(bedrock::OkIfErrno(
      bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, path, kDirectoryMode),
      EEXIST));
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, path,
                                O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  RETURN_IF_ERROR(LockWhole(directory));
  RETURN_IF_ERROR(MakeDirectory(directory, kObjects, "."));
  RETURN_IF_ERROR(MakeDirectory(directory, kRecipes, "."));
  RETURN_IF_ERROR(SyncDirectory(directory, ".."));
  return std::unique_ptr<Store>(
      new Store(std::move(directory), std::move(functions)));
}

absl::StatusOr<ObjectId> Store::WriteNew(const Bytes &bytes) {
  // What a crash left there is of no use.
  RETURN_IF_ERROR(bedrock::OkIfErrno(
      bedrock::syscalls::unlinkat(directory_, kNew, 0), ENOENT));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(
                       directory_, kNew,
                       O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, kFileMode));
  Blake3 hash;
  RETURN_IF_ERROR(
      ForEachBlock(bytes, [&](uint64_t offset, std::span<const uint8_t> data) {
        hash.Update(data);
        return WriteAll(file, offset, data);
      }));
  RETURN_IF_ERROR(bedrock::syscalls::fsync(file));
  RETURN_IF_ERROR(bedrock::syscalls::close(std::move(file)));
  ObjectId id = {.hash = hash.Digest()};
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> written,
                   OpenFile(directory_, kNew, ReadFrom::kDisk));
  RETURN_IF_ERROR(CheckId(*written, id));
  return id;
}

absl::Status Store::NameNew(std::string_view directory, const ObjectId &id) {
  std::string parent = DirectoryOf(directory, id);
  RETURN_IF_ERROR(MakeDirectory(directory_, parent, directory));
  // In place of a file of that name: it is no better than the new one.
  RETURN_IF_ERROR(bedrock::syscalls::renameat2(directory_, kNew, directory_,
                                               PathOf(directory, id), 0));
  return SyncDirectory(directory_, parent);
}

absl::StatusOr<ObjectId> Store::Put(const Bytes &bytes) {
  ASSIGN_OR_RETURN(ObjectId id, WriteNew(bytes));
  RETURN_IF_ERROR(NameNew(kObjects, id));
  return id;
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
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> file,
      OpenFile(directory_, PathOf(kind, id),
               care == Care::kProve ? ReadFrom::kDisk : ReadFrom::kAnywhere));
  // A process that was stopped right after it gave the name did not sync it.
  if (care == Care::kProve) {
    RETURN_IF_ERROR(SyncDirectory(directory_, DirectoryOf(kind, id)));
  }
  return file;
}

absl::StatusOr<std::optional<Recipe>> Store::FindRecipe(
    const ObjectId &id) const {
  return FindRecipe(id, Care::kServe, {});
}

absl::StatusOr<std::optional<Recipe>> Store::FindRecipe(
    const ObjectId &id, Care care, const Recipes &before) const {
  auto planned = before.find(id);
  if (planned != before.end()) return planned->second;
  absl::StatusOr<std::shared_ptr<const Bytes>> file =
      OpenNamed(kRecipes, id, care);
  if (bedrock::CarriedErrno(file.status()) == ENOENT) return std::nullopt;
  RETURN_IF_ERROR(file.status());
  std::string text;
  RETURN_IF_ERROR(ForEachBlock(
      **file, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        text.append(data.begin(), data.end());
        return absl::OkStatus();
      }));
  ASSIGN_OR_RETURN(Recipe recipe, DecodeRecipe(text));
  if (recipe.object != id) {
    return absl::DataLossError(absl::StrCat("The recipe of object ", id.Hex(),
                                            " makes ", recipe.object.Hex()));
  }
  return recipe;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Get(
    const ObjectId &id) const {
  Opened opened;
  return Get(id, Care::kServe, {}, opened);
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Get(const ObjectId &id,
                                                        Care care,
                                                        const Recipes &before,
                                                        Opened &opened) const {
  auto [known, is_new] = opened.try_emplace(id);
  if (!is_new) {
    if (known->second != nullptr) return known->second;
    // Commit refuses it, so the store was changed by something else.
    return absl::DataLossError(
        absl::StrCat("The recipe of object ", id.Hex(), " needs that object"));
  }
  absl::StatusOr<std::shared_ptr<const Bytes>> bytes =
      OpenNamed(kObjects, id, care);
  if (bedrock::CarriedErrno(bytes.status()) == ENOENT) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe,
                     FindRecipe(id, care, before));
    if (!recipe.has_value()) {
      return absl::NotFoundError(
          absl::StrCat("The store does not have object ", id.Hex()));
    }
    bytes = Make(*recipe, care, before, opened);
  } else if (bytes.ok() && care == Care::kProve) {
    RETURN_IF_ERROR(CheckId(**bytes, id));
  }
  RETURN_IF_ERROR(bytes.status());
  opened[id] = *bytes;
  return bytes;
}

absl::StatusOr<std::shared_ptr<const Bytes>> Store::Make(const Recipe &recipe,
                                                         Care care,
                                                         const Recipes &before,
                                                         Opened &opened) const {
  auto function = absl::c_find_if(functions_, [&](const auto &candidate) {
    return candidate->name() == recipe.function &&
           candidate->version() == recipe.version;
  });
  if (function == functions_.end()) {
    return absl::UnimplementedError(
        absl::StrCat("There is no function ", recipe.function, " of version ",
                     recipe.version));
  }
  std::vector<std::shared_ptr<const Bytes>> inputs;
  for (const ObjectId &input : recipe.inputs) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Get(input, care, before, opened));
    inputs.push_back(std::move(bytes));
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> made,
                   (*function)->Open(recipe.parameters, std::move(inputs)));
  if (made->size() != recipe.size) {
    return absl::DataLossError(absl::StrCat("Object ", recipe.object.Hex(),
                                            " was made with ", made->size(),
                                            " bytes, not ", recipe.size));
  }
  if (care == Care::kProve) RETURN_IF_ERROR(CheckId(*made, recipe.object));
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
  Opened opened = {{id, nullptr}};
  return Make(*recipe, care, {}, opened);
}

absl::Status Store::Check(const Conversion &conversion,
                          const Recipes &before) const {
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

  Opened opened;
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rebuilt,
                   Make(recipe, Care::kProve, before, opened));
  // Without an original it is compared with itself: a function that says that
  // it filled a block and did not may pass by its id, for an object of zeros.
  RETURN_IF_ERROR(CheckSame(
      conversion.original != nullptr ? *conversion.original : *rebuilt,
      *rebuilt));
  // By its old recipe, if that is all that the store has of it.
  absl::StatusOr<std::shared_ptr<const Bytes>> known = Get(recipe.object);
  if (absl::IsNotFound(known.status())) return absl::OkStatus();
  RETURN_IF_ERROR(known.status());
  return CheckSame(**known, *rebuilt);
}

absl::Status Store::WriteRecipe(const Recipe &recipe) {
  RETURN_IF_ERROR(WriteNew(TextBytes(EncodeRecipe(recipe))).status());
  RETURN_IF_ERROR(NameNew(kRecipes, recipe.object));
  ASSIGN_OR_RETURN(std::optional<Recipe> written,
                   FindRecipe(recipe.object, Care::kProve, {}));
  if (written == recipe) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat("The recipe of object ",
                                          recipe.object.Hex(),
                                          " did not come back as written"));
}

absl::Status Store::Commit(std::span<const Conversion> plan) {
  Recipes checked;
  for (const Conversion &conversion : plan) {
    if (checked.contains(conversion.recipe.object)) {
      return absl::InvalidArgumentError(absl::StrCat(
          "A plan has two recipes of object ", conversion.recipe.object.Hex()));
    }
    RETURN_IF_ERROR(Check(conversion, checked));
    checked.emplace(conversion.recipe.object, conversion.recipe);
  }
  for (const Conversion &conversion : plan) {
    RETURN_IF_ERROR(WriteRecipe(conversion.recipe));
  }
  return absl::OkStatus();
}

absl::Status Store::Verify(const ObjectId &id) const {
  Opened opened;
  return Get(id, Care::kProve, {}, opened).status();
}

absl::Status Store::Restore(const ObjectId &id) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                   MakeAgain(id, Care::kServe));
  ASSIGN_OR_RETURN(ObjectId written, WriteNew(*bytes));
  if (written != id) {
    return absl::DataLossError(
        absl::StrCat("Object ", id.Hex(), " was made as ", written.Hex()));
  }
  return NameNew(kObjects, id);
}

absl::Status Store::RemoveStored(const ObjectId &id) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rebuilt,
                   MakeAgain(id, Care::kProve));
  std::string path = PathOf(kObjects, id);
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> stored,
                   OpenFile(directory_, path, ReadFrom::kDisk));
  RETURN_IF_ERROR(CheckSame(*stored, *rebuilt));
  RETURN_IF_ERROR(bedrock::syscalls::unlinkat(directory_, path, 0));
  return SyncDirectory(directory_, DirectoryOf(kObjects, id));
}

}  // namespace refold
