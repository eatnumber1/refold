// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The objects that refold keeps, and the recipes of those that it can make from
// them. A directory of three:
//
//   objects/ab/cdef...  the bytes of a stored object, by its id
//   recipes/ab/cdef...  the recipe of a derived one, by the id of what it makes
//   new                 what is being written, until it is whole and synced
//
// An object may have both. What a crash leaves is whole: a file gets its name
// only when it is on the disk.
//
// There is no limit yet on how many recipes lie under one object, nor on how
// many files it opens. RemoveStored makes only the object that it removes once
// more, not those above it.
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

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"

namespace refold {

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
  // The store in the directory at `path`, which is made if there is none.
  // kFailedPrecondition while another process has it open.
  static absl::StatusOr<std::unique_ptr<Store>> Open(const std::string &path,
                                                     Functions functions);

  // Stores the bytes, reads them back from the disk, and returns their id.
  absl::StatusOr<ObjectId> Put(const Bytes &bytes);

  // The object, from its own bytes if they are stored and otherwise by its
  // recipe. kNotFound if the store has neither. Reading it does not find
  // damage: that is for Verify.
  absl::StatusOr<std::shared_ptr<const Bytes>> Get(const ObjectId &id) const;
  absl::StatusOr<bool> IsStored(const ObjectId &id) const;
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
  // The objects that were opened for one other. Null while it is being opened.
  using Opened = absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>>;

  Store(bedrock::FileDescriptor directory, Functions functions)
      : directory_(std::move(directory)), functions_(std::move(functions)) {}

  // As above, with the recipes of a plan `before` those of the store.
  absl::StatusOr<std::optional<Recipe>> FindRecipe(const ObjectId &id,
                                                   Care care,
                                                   const Recipes &before) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> OpenNamed(std::string_view kind,
                                                         const ObjectId &id,
                                                         Care care) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> Get(const ObjectId &id,
                                                   Care care,
                                                   const Recipes &before,
                                                   Opened &opened) const;
  absl::StatusOr<std::shared_ptr<const Bytes>> Make(const Recipe &recipe,
                                                    Care care,
                                                    const Recipes &before,
                                                    Opened &opened) const;
  // By its recipe, whether or not it is stored.
  absl::StatusOr<std::shared_ptr<const Bytes>> MakeAgain(const ObjectId &id,
                                                         Care care) const;
  absl::Status Check(const Conversion &conversion, const Recipes &before) const;
  absl::Status WriteRecipe(const Recipe &recipe);
  // Writes `bytes` to the file `new` and syncs it, and returns its id.
  absl::StatusOr<ObjectId> WriteNew(const Bytes &bytes);
  // Gives it its name, and syncs that.
  absl::Status NameNew(std::string_view directory, const ObjectId &id);

  // Locked as long as the store is open.
  bedrock::FileDescriptor directory_;
  Functions functions_;
};

}  // namespace refold

#endif  // REFOLD_STORE_H_
