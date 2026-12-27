// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The objects that refold keeps, and the recipes of those that it can make from
// them. A directory of five:
//
//   refold-store        says that it is a store, and in which form
//   objects/ab/cdef...  the bytes of a stored object, by its id
//   recipes/ab/cdef...  the recipe of a derived one, by the id of what it makes
//   places/ab/cdef...   where the file is that is an object, but is not in the
//                       store, by its id: such as an archive that is left where
//                       it is
//   new                 what is being written, until it is whole and synced
//
// An object may have all of them. What a crash leaves is whole: a file gets its
// name only when it is on the disk.
//
// An object may be made of any number of files: few of them are open at a time.
// There is no limit yet on how many recipes lie under one object. RemoveStored
// makes only the object that it removes once more, not those above it.
#ifndef REFOLD_STORE_H_
#define REFOLD_STORE_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/file_pool.h"

namespace refold {

// The id of `bytes`, read to their end.
absl::StatusOr<ObjectId> IdOf(const Bytes &bytes);

// Calls `visit(offset, data)` for all of `bytes`, a block at a time in their
// order.
using BlockVisitor =
    absl::FunctionRef<absl::Status(uint64_t, std::span<const uint8_t>)>;
absl::Status ForEachBlock(const Bytes &bytes, BlockVisitor visit);
// The same, and kDataLoss after the last block if they are not those of `id`.
absl::Status ReadWhole(const Bytes &bytes, const ObjectId &id,
                       BlockVisitor visit);

using Functions = std::vector<std::shared_ptr<const Function>>;

// One object that a plan makes derived.
struct Conversion {
  Recipe recipe;
  // The object itself, where the store does not have it: a file outside, or
  // null for one that is only a step of the plan and has no original. That one
  // is held to its id alone.
  std::shared_ptr<const Bytes> original;
};

// Several threads may read at once. A call that changes the store must have it
// alone.
class Store {
 public:
  enum class IfMissing : uint8_t { kMake, kFail };
  // The store in the directory at `path`. kFailedPrecondition while another
  // process has it open, and for a directory that holds other files. With
  // kFail, kNotFound for a directory that is not there or is not a store, and
  // nothing is made in it.
  static absl::StatusOr<std::unique_ptr<Store>> Open(
      const std::string &path, Functions functions,
      IfMissing if_missing = IfMissing::kMake);

  // Stores the bytes, reads them back from the disk, and returns their id.
  absl::StatusOr<ObjectId> Put(const Bytes &bytes);

  // Remembers the file at `path` as an object, without copying it, and returns
  // its id. From then on what is made from it is lost if the file is, until a
  // file with the same bytes is located or put. kAborted if it changes
  // meanwhile.
  absl::StatusOr<ObjectId> Locate(const std::string &path);

  // What Get gives may be kept as long as it is wanted. But after RemoveStored
  // a read of it may fail with kNotFound, if it had the removed bytes: Get then
  // gives the object again.
  //
  // The object, from its own bytes if they are stored, else from its file where
  // that was located, if it has the size and the time that it had then, and
  // else by its recipe. kNotFound if there is none of these. Reading it does
  // not find damage: that is for Verify.
  absl::StatusOr<std::shared_ptr<const Bytes>> Get(const ObjectId &id) const;
  // Those of `ids` that need no located file: they were read from their stored
  // bytes, or made by their recipes of such objects, and are what their ids
  // say.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> ProveWhole(
      const absl::flat_hash_set<ObjectId> &ids) const;
  // Every object that the store has bytes, a place or a recipe of, in the order
  // of ids.
  absl::StatusOr<std::vector<ObjectId>> List() const;
  absl::StatusOr<bool> IsStored(const ObjectId &id) const;
  // The file that it is, whether or not that is still so.
  absl::StatusOr<std::optional<Place>> FindPlace(const ObjectId &id) const;
  // The same if it is still so, as far as its size and time tell.
  absl::StatusOr<std::optional<Place>> FindGoodPlace(const ObjectId &id) const;
  absl::StatusOr<std::optional<Recipe>> FindRecipe(const ObjectId &id) const;

  // Takes the recipes of a plan, in an order in which each one's inputs are in
  // the store or made by one before it. Takes none of them unless every object
  // was made by its recipe, from what the disk has, and is byte for byte the
  // original and what the store has of it. kInvalidArgument for a recipe that
  // needs the object that it makes. Removes nothing.
  absl::Status Commit(std::span<const Conversion> plan);

  // Reads the object, and all that it is made from, from the disk to its end.
  // kDataLoss if one of them is not what its id says.
  absl::Status Verify(const ObjectId &id) const;
  // The same for each of `ids`, one after what it is made from, so that what
  // many share is read once. Stops at the first error of `report`.
  absl::Status VerifyEach(std::span<const ObjectId> ids,
                          absl::FunctionRef<absl::Status(
                              const ObjectId &id, const absl::Status &status)>
                              report) const;

  // Stores the bytes that the object's recipe makes, in place of any that are
  // stored, which may be damaged. kFailedPrecondition if there is no recipe.
  absl::Status Restore(const ObjectId &id);

  // Removes the bytes of an object that has a recipe, after it was made by that
  // recipe once more and compared with them, and each object that it is made
  // from was found whole. kFailedPrecondition if there is no recipe.
  absl::Status RemoveStored(const ObjectId &id);

 private:
  using Recipes = absl::flat_hash_map<ObjectId, Recipe>;
  enum class Care : uint8_t {
    kServe,
    // For what bytes are removed on the strength of: every file is read from
    // the disk and its name is synced, and every object is checked against its
    // id. An input that is damaged now may be repaired later, and then a recipe
    // that fits only the damaged one is worth nothing.
    kProve,
  };
  struct Opened {
    // The objects that were opened for one other. Null while it is being
    // opened.
    absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>> objects;
    // Those that kProve found to be what their ids say, as Get finds them. It
    // may be shared by a plan, so that a CHD that a hundred files of a disc are
    // made from is hashed once, and not held open.
    absl::flat_hash_set<ObjectId> &proved;
    // Whether located files are read. `proved` is then of those reads alone.
    bool with_places = true;
  };

  Store(bedrock::FileDescriptor directory, std::shared_ptr<FilePool> files,
        Functions functions)
      : directory_(std::move(directory)),
        files_(std::move(files)),
        functions_(std::move(functions)) {}

  absl::StatusOr<std::optional<Place>> FindPlace(const ObjectId &id,
                                                 Care care) const;
  // As above, with the recipes of a plan `before` those of the store.
  absl::StatusOr<std::optional<Recipe>> FindRecipe(const ObjectId &id,
                                                   Care care,
                                                   const Recipes &before) const;
  // All of a small file of the store; nullopt if it is not there.
  absl::StatusOr<std::optional<std::string>> ReadNamed(std::string_view kind,
                                                       const ObjectId &id,
                                                       Care care) const;
  // The file of an object that is not in the store. kNotFound if it was not
  // located, or is not there any more or not as it was.
  absl::Status VerifyEach(std::span<const ObjectId> ids, bool with_places,
                          absl::FunctionRef<absl::Status(
                              const ObjectId &id, const absl::Status &status)>
                              report) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> OpenLocated(const ObjectId &id,
                                                           Care care) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> OpenNamed(std::string_view kind,
                                                         const ObjectId &id,
                                                         Care care) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> Get(const ObjectId &id,
                                                   Care care,
                                                   const Recipes &before,
                                                   Opened &opened) const;
  // The function that the recipe names.
  absl::StatusOr<const Function *absl_nonnull> FunctionOf(
      const Recipe &recipe) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> Make(const Recipe &recipe,
                                                    Care care,
                                                    const Recipes &before,
                                                    Opened &opened) const;
  // By its recipe, whether or not it is stored.
  absl::StatusOr<std::shared_ptr<const Bytes>> MakeAgain(const ObjectId &id,
                                                         Care care) const;
  absl::Status Check(const Conversion &conversion, const Recipes &before,
                     absl::flat_hash_set<ObjectId> &proved) const;
  absl::Status WriteRecipe(const Recipe &recipe);
  // Writes `bytes` to the file `new` and syncs it, and returns its id.
  absl::StatusOr<ObjectId> WriteNew(const Bytes &bytes);
  // Gives it its name, and syncs that.
  absl::Status NameNew(std::string_view directory, const ObjectId &id);

  // Locked as long as the store is open, or an object that Get gave is kept.
  bedrock::FileDescriptor directory_;
  std::shared_ptr<FilePool> files_;
  Functions functions_;

  // Objects that were made by a function that keeps its work, those used last
  // at the end, so that ten thousand files of one solid archive are not ten
  // thousand times the work of the last. Empty at the beginning and the end of
  // each call that changes the store: what was made of removed bytes, or by a
  // recipe that was not taken, is not used again.
  class Kept {
   public:
    std::shared_ptr<const Bytes> Find(const ObjectId &id);
    void Keep(const ObjectId &id, std::shared_ptr<const Bytes> bytes);
    void Clear();

   private:
    struct Object {
      ObjectId id;
      std::shared_ptr<const Bytes> bytes;
    };
    absl::Mutex mutex_;
    std::vector<Object> objects_ ABSL_GUARDED_BY(mutex_);
  };
  mutable Kept kept_;
};

}  // namespace refold

#endif  // REFOLD_STORE_H_
