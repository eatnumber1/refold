// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The objects that refold keeps, and the recipes of those that it can make from
// them. A directory of these:
//
//   refold-store        says that it is a store, and in which form
//   objects/ab/cdef...  the bytes of a stored object, by its id
//   recipes/ab/cdef...  the recipe of a derived one, by the id of what it makes
//   places/ab/cdef...   where the file is that is an object, but is not in the
//                       store, by its id: such as an archive that is left where
//                       it is
//   hashes/ab/cdef...   the hashes that prove a part of an object that has more
//                       than one (refold/core/hash_tree.h), by its id
//   roots/ab/cdef...    that the store was asked to keep this object
//   former/ab/cdef...   what it had of an object before the present recipe
//                       (refold/core/note.h)
//   new, new-note       what is being written, until it is whole and synced
//
// An object may have all of them. What a crash leaves is whole: a file gets its
// name only when it is on the disk, and the hashes of an object get theirs
// before it does.
//
// An object may be made of any number of files: few of them are open at a time.
// There is no limit yet on how many recipes lie under one object. RemoveStored
// makes only the object that it removes once more, not those above it.
#ifndef REFOLD_STORE_H_
#define REFOLD_STORE_H_

#include <cstddef>
#include <cstdint>
#include <map>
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
#include "refold/checked_bytes.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/pieces.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/file_pool.h"
#include "refold/function_set.h"
#include "refold/opened_objects.h"
#include "refold/read_order.h"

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

// One object that a plan makes derived.
struct Conversion {
  Recipe recipe;
  // The object itself, where the store does not have it: a file outside, or
  // null for one that is only a step of the plan and has no original. That one
  // is held to its id alone. It outlives this.
  const Bytes *absl_nullable original = nullptr;
};

// Several threads may read at once. A call that changes the store must have it
// alone.
class Store {
 public:
  enum class IfMissing : uint8_t { kMake, kFail };
  // The store in the directory at `path`. `version` is that of this program,
  // for what is written and for what an error says, and has at most
  // kMostVersionBytes. kFailedPrecondition while
  // another process has it open, and for a directory that holds other files.
  // With kFail, kNotFound for a directory that is not there or is not a store,
  // and nothing is made in it.
  static absl::StatusOr<std::unique_ptr<Store>> Open(
      const std::string &path, Functions functions,
      IfMissing if_missing = IfMissing::kMake,
      std::string_view version = "unknown");

  // Stores the bytes, reads them back from the disk, and returns their id.
  // Removes a recipe of theirs that cannot be read.
  absl::StatusOr<ObjectId> Put(const Bytes &bytes);

  // Remembers the file at `path` as an object, without copying it, and returns
  // its id. From then on what is made from it is lost if the file is, until a
  // file with the same bytes is located or put. kAborted if it changes
  // meanwhile.
  absl::StatusOr<ObjectId> Locate(const std::string &path);

  // The store must outlive what Get gives. After RemoveStored a read of it may
  // fail with kNotFound, if it had the removed bytes: Get then gives the object
  // again.
  //
  // The object, from its own bytes if they are stored, else from its file where
  // that was located, if it has the size and the time that it had then, and
  // else by its recipe. kNotFound if there is none of these.
  //
  // A read gives no byte that is not the original's (refold/checked_bytes.h),
  // from wherever it comes, and nor does one of an object that it is made from.
  // kDataLoss says where it comes from, and by which version of refold a recipe
  // was proved that makes other bytes now. kFailedPrecondition if the hashes
  // that prove it are damaged: Verify makes them again.
  //
  // What the object is made from is opened when it is first read, so its errors
  // may come only then.
  absl::StatusOr<std::unique_ptr<const Bytes>> Get(const ObjectId &id) const;
  // Those of `ids` that need no located file: they were read from their stored
  // bytes, or made by their recipes of such objects, and are what their ids
  // say. Unless it is a dry run, their hashes are written again as by Verify,
  // so that they can be read.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> ProveWhole(
      const absl::flat_hash_set<ObjectId> &ids, bool dry_run);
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
  // needs the object that it makes. Removes nothing. An object that the store
  // can make without a file outside it keeps the recipe or the bytes that it
  // has, if the new recipe needs one. Nor does one that a normal root needs
  // take a recipe that is deep (IsDeep), unless what it has is no better.
  absl::Status Commit(std::span<const Conversion> plan);

  // Notes that the store was asked to keep the object. It keeps the objects of
  // the files of a manifest too. Without a mode it is that of the root if it is
  // one, and else normal. A root that is normal stays so, whatever the mode is:
  // somebody else may have asked for the same bytes, and only SetMode takes it
  // to the deep archive. kNotFound for one that the store has nothing of.
  absl::Status AddRoot(const ObjectId &id, bool is_manifest = false,
                       std::optional<Mode> mode = std::nullopt);
  // Of a root. What the store has stays as it is (refold/upgrade.h). kNotFound
  // if it is none.
  absl::Status SetMode(const ObjectId &id, Mode mode);
  absl::StatusOr<Mode> ModeOf(const ObjectId &id) const;
  // That it was asked to keep it no longer. Removes nothing else. kNotFound if
  // it is no root.
  absl::Status RemoveRoot(const ObjectId &id);
  absl::StatusOr<std::vector<Root>> Roots() const;
  // The text of the store's own limits (refold/read_limits.h), empty if it has
  // none. People may write the file too, so the text may be anything.
  absl::StatusOr<std::string> ReadLimitsFile() const;
  absl::Status WriteLimitsFile(std::string_view text);
  // The roots, the files of their manifests, and all that these are made from
  // by their recipes, also what the store has nothing of.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> Needed() const;
  // The roots, and the files of their manifests.
  absl::StatusOr<std::vector<ObjectId>> AskedFor() const;
  // Those of the normal roots. The roots of `instead` count as if they had that
  // mode.
  using Modes = absl::flat_hash_map<ObjectId, Mode>;
  absl::StatusOr<std::vector<ObjectId>> AskedForNormal(
      const Modes &instead = {}) const;
  // The root, and the files of its manifest if it is one. kNotFound if it is no
  // root.
  absl::StatusOr<std::vector<ObjectId>> AskedForBy(const ObjectId &root) const;
  // Those that a normal root needs, as Needed has them. All others are of the
  // deep archive, or are not needed.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> NeededByNormal() const;
  // Whether a read of the object may take any time: its bytes are not stored,
  // and a deep function makes it, or something that it is made from.
  absl::StatusOr<bool> IsDeep(const ObjectId &id) const;
  // Whether it has a recipe of a deep function, whatever its inputs are and
  // whether or not its bytes are stored too.
  absl::StatusOr<bool> IsMadeDeep(const ObjectId &id) const;
  // What the store had of an object before its recipe.
  absl::StatusOr<std::optional<Former>> FindFormer(const ObjectId &id) const;

  struct Spare {
    ObjectId id;
    // Of its own bytes in the store.
    uint64_t size = 0;
    // Whether it can be made by its recipe, so that only those bytes are to go.
    bool is_needed = false;
  };
  // What Free would remove if all goes well: what is not needed, and the bytes
  // that a recipe took the place of. Reads no object but the manifests.
  absl::StatusOr<std::vector<Spare>> FindSpare() const;
  // Removes them for good. But first each needed object that had a former form
  // is made by its recipe, from what the disk has, and is compared with its id
  // and with its former bytes. For one that comes out wrong, `report` gets the
  // error, and its former form stays with all that it needs. For the others
  // `report` gets OK once they are removed. The bytes of an object that a
  // normal root needs, and that is deep without them, stay. Stops at the first
  // error of `report`, and removes nothing if it is not known what is needed.
  absl::Status Free(absl::FunctionRef<absl::Status(const Spare &spare,
                                                   const absl::Status &status)>
                        report);

  // How many bytes the store has for the object itself, and not for what it is
  // made from: its own, its recipe and its hashes. Without bytes that Free
  // removes, or would if no normal root needed them. 0 for a file outside, and
  // for what the store has nothing of.
  absl::StatusOr<uint64_t> BytesFor(const ObjectId &id) const;
  // How many of these are its own bytes beside a recipe, by Restore. They stay
  // whatever other recipe it gets.
  absl::StatusOr<uint64_t> RestoredBytes(const ObjectId &id) const;

  // With what a better form of the object was looked for. Empty if that is not
  // known, also because the note is damaged: then it is looked for again.
  absl::StatusOr<Tried> FindTried(const ObjectId &id) const;
  absl::Status NoteTried(const ObjectId &id, const std::string &candidate,
                         uint32_t number);
  // Puts back what the store had of the object before its recipe: its bytes if
  // it still has them, and they are right, or else the recipe before, which is
  // proved as by Commit. That one's own former form is then the recipe that it
  // takes the place of. kFailedPrecondition if there is no former form.
  absl::Status Undo(const ObjectId &id);
  // Has the object only as its bytes, which must be stored and right: its
  // recipe and any former form go. So other objects that it was made from can
  // be made from it.
  absl::Status KeepOnlyBytes(const ObjectId &id);

  // How many recipes of needed objects name each function, by name and version.
  absl::StatusOr<std::map<std::pair<std::string, uint32_t>, uint64_t>>
  FunctionsInUse() const;
  bool Knows(std::string_view function, uint32_t version) const;

  // As it was given to Open.
  const std::string &version() const { return version_; }

  // Reads the object, and all that it is made from, from the disk to its end.
  // kDataLoss if one of them is not what its id says. If they are, their hashes
  // are written again where they were missing or damaged.
  absl::Status Verify(const ObjectId &id);
  // The same for each of `ids`, one after what it is made from, so that what
  // many share is read once. Stops at the first error of `report`.
  absl::Status VerifyEach(std::span<const ObjectId> ids,
                          absl::FunctionRef<absl::Status(
                              const ObjectId &id, const absl::Status &status)>
                              report);

  // Stores the bytes that the object's recipe makes, in place of any that are
  // stored, which may be damaged. kFailedPrecondition if there is no recipe.
  absl::Status Restore(const ObjectId &id);

  // Removes the bytes of an object that has a recipe, also one that needs a
  // file outside the store, after it was made by that recipe once more and
  // compared with them, and each object that it is made from was found whole.
  // kFailedPrecondition if there is no recipe, or if it is deep and a normal
  // root needs the object.
  absl::Status RemoveStored(const ObjectId &id);

 private:
  using Recipes = absl::flat_hash_map<ObjectId, Recipe>;
  // What is kept of the tree of each object (TreeHasher::Tree).
  using Hashes = absl::flat_hash_map<ObjectId, std::string>;
  enum class Care : uint8_t {
    kServe,
    // For what bytes are removed on the strength of: every file is read from
    // the disk and its name is synced, and every object is checked against its
    // id. An input that is damaged now may be repaired later, and then a recipe
    // that fits only the damaged one is worth nothing.
    kProve,
  };
  // When the file of an object is read that was located.
  enum class Places : uint8_t {
    kFirst,
    // Only if there is no recipe, so that every recipe is proved.
    kLast,
    kNever,
  };
  // The objects that kProve opened for one other.
  struct Opened {
    // Null while it is being opened.
    absl::flat_hash_map<ObjectId, const Bytes *absl_nullable> objects;
    OpenedObjects owned = {};
    // An object that is kept (KeptObjects) may stay longer than the one that it
    // is opened for, and so has its own. This is of the latter.
    const Opened *absl_nullable above = nullptr;
    // Those that kProve found to be what their ids say, as Get finds them. It
    // may be shared by a plan, so that a CHD that a hundred files of a disc are
    // made from is hashed once, and not held open.
    absl::flat_hash_set<ObjectId> &proved;
    // Where kProve puts the hashes of those whose own are missing or damaged,
    // unless it is null.
    Hashes *absl_nullable lost_hashes = nullptr;
    // `proved` is of reads with the same one alone.
    Places places = Places::kFirst;
  };

  // As many as are read at one time, by some threads and in some depth.
  static constexpr size_t kParts = 64;
  // Far below 1024, what a process may usually have.
  static constexpr size_t kOpenFiles = 128;

  // `of_files` is `directory` too.
  Store(bedrock::FileDescriptor directory, bedrock::FileDescriptor of_files,
        Functions functions, std::string_view version)
      : directory_(std::move(directory)),
        files_(std::move(of_files), kOpenFiles),
        functions_(std::move(functions)),
        version_(version) {}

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
  absl::Status VerifyEach(std::span<const ObjectId> ids, Places places,
                          Hashes *absl_nullable lost_hashes,
                          absl::FunctionRef<absl::Status(
                              const ObjectId &id, const absl::Status &status)>
                              report) const;
  // The file of an object that is not in the store. kNotFound if it was not
  // located, or is not there any more or not as it was.
  absl::StatusOr<std::unique_ptr<const Bytes>> OpenLocated(const ObjectId &id,
                                                           Care care) const;
  absl::StatusOr<std::unique_ptr<const Bytes>> OpenNamed(std::string_view kind,
                                                         const ObjectId &id,
                                                         Care care) const;
  // What an object is read from: its bytes, or else a recipe.
  struct Source {
    std::unique_ptr<const Bytes> bytes{};
    std::optional<Recipe> recipe{};
    // For an error.
    std::string name;
  };
  absl::StatusOr<Source> FindSource(const ObjectId &id, Care care,
                                    const Recipes &before, Places places) const;
  struct Reader;
  class LateInput;
  class Served;
  // The object for kServe, and for `reader`, if it is not null, to read. It
  // must not need that object, or it would be a circle.
  absl::StatusOr<std::unique_ptr<const Bytes>> Serve(
      const ObjectId &id, const Reader *absl_nullable reader) const;
  // The object for kProve, found to be what its id says. `opened` owns it, and
  // what is opened for it.
  absl::StatusOr<const Bytes *absl_nonnull> Prove(const ObjectId &id,
                                                  const Recipes &before,
                                                  Opened &opened) const;
  // `bytes` as what is given out: each read is checked. `source` says where
  // they come from.
  absl::StatusOr<std::unique_ptr<const Bytes>> Checked(
      const ObjectId &id, std::unique_ptr<const Bytes> bytes,
      std::string source) const;
  // For an error: what makes the object, and which refold said that it does.
  std::string SourceOf(const Recipe &recipe) const;
  // The function that the recipe names.
  absl::StatusOr<const Function *absl_nonnull> FunctionOf(
      const Recipe &recipe) const;
  // The object, which reads `inputs`.
  absl::StatusOr<std::unique_ptr<const Bytes>> MakeFrom(const Recipe &recipe,
                                                        Inputs inputs) const;
  // The object for kProve, but not compared with its id. `opened` owns what is
  // opened for it, and has to outlive it.
  absl::StatusOr<std::unique_ptr<const Bytes>> Make(const Recipe &recipe,
                                                    const Recipes &before,
                                                    Opened &opened) const;
  // kFailedPrecondition if there is none.
  absl::StatusOr<Recipe> NeedRecipe(const ObjectId &id, Care care) const;
  // The object for kProve by its recipe, whether or not it is stored.
  absl::StatusOr<std::unique_ptr<const Bytes>> ProveRecipe(
      const ObjectId &id, absl::flat_hash_set<ObjectId> &proved,
      Places places) const;
  struct Proof {
    // Of the object, as TreeHasher::Tree has them.
    std::string hashes;
    // Of the recipe.
    std::vector<uint64_t> input_sizes;
    // Whether the store could not give the object until now.
    bool was_lost = false;
  };
  absl::StatusOr<Proof> Check(const Conversion &conversion,
                              const Recipes &before,
                              absl::flat_hash_set<ObjectId> &proved) const;
  absl::Status WriteRecipe(const Recipe &recipe);
  // Writes `bytes` to the file `new` and syncs it, and returns its id.
  absl::StatusOr<TreeHasher::Tree> WriteNew(const Bytes &bytes);
  // Gives the file `name` that of the object in `directory`, and syncs that.
  absl::Status NameNew(std::string_view name, std::string_view directory,
                       const ObjectId &id);
  absl::Status WriteLostHashes(Hashes &lost);
  absl::Status WriteNote(std::string_view kind, const ObjectId &id,
                         std::string_view text);
  // Removes the note if there is nothing in it.
  absl::Status WriteFormer(const Former &former);
  // Of the file, or 0 if there is none.
  absl::StatusOr<uint64_t> SizeOf(std::string_view kind,
                                  const ObjectId &id) const;
  // OK if there is none.
  absl::Status Remove(std::string_view kind, const ObjectId &id);
  absl::Status ListKind(std::string_view kind,
                        std::vector<ObjectId> &ids) const;
  absl::StatusOr<std::optional<Root>> FindRoot(const ObjectId &id) const;
  // Adds the root, and the files of its manifest if it is one.
  absl::Status AddAskedFor(const Root &root, std::vector<ObjectId> &ids) const;
  // Before the object's bytes are stored: that its recipe does without them, if
  // it has one that needs no file outside the store. If that cannot be read,
  // nothing says so and the bytes stay.
  absl::Status NoteNeedless(const ObjectId &id);
  // Before `recipe` is written: what the store has of its object now.
  absl::Status NoteFormer(const Recipe &recipe);
  // Whether its object would then need a file outside the store, and needs none
  // now.
  absl::StatusOr<bool> WouldNeedFiles(const Recipe &recipe) const;
  // The same as IsDeep of an object that has only this recipe.
  absl::StatusOr<bool> IsDeep(const Recipe &recipe) const;
  // Whether its object, which the store has, would be deep by it, and must not
  // be, and is not now.
  absl::StatusOr<bool> WouldBeTooDeep(const Recipe &recipe) const;
  // Whether its stored bytes are all that keeps it from being deep, and it is
  // one of `normal`, those that a normal root needs.
  absl::StatusOr<bool> IsOnlyFastForm(
      const ObjectId &id, const absl::flat_hash_set<ObjectId> &normal) const;
  // Adds the objects and all that they are made from by their recipes.
  absl::Status AddNeeded(std::vector<ObjectId> next,
                         absl::flat_hash_set<ObjectId> &needed) const;
  // Checks what the proof that nothing needed is removed begins with
  // (refold/core/proof/lean/Refold/Sweep.lean).
  absl::Status CheckClosed(const absl::flat_hash_set<ObjectId> &needed) const;
  absl::StatusOr<std::vector<Spare>> FindSpare(
      const absl::flat_hash_set<ObjectId> &needed) const;
  // Of all that lies under `inputs`, the objects that are only files outside.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> OutsideFilesOf(
      const std::vector<ObjectId> &inputs) const;
  // That the object's recipe makes it, and the same as its bytes if it has any.
  // Without a recipe, that its bytes are right: a crash may have come between
  // the note and the recipe.
  absl::Status ProveWithoutFormer(const ObjectId &id,
                                  absl::flat_hash_set<ObjectId> &proved) const;
  // That the recipe makes the stored bytes.
  absl::Status CompareStored(const ObjectId &id,
                             absl::flat_hash_set<ObjectId> &proved,
                             Places places) const;
  // Leaves `new` as it is. Writes nothing for an object that has none.
  absl::Status WriteHashes(const ObjectId &id, std::string_view hashes);
  // Names what WriteNew wrote as the bytes of the object that it is.
  absl::Status StoreNew(const TreeHasher::Tree &written);

  // Locked as long as the store is open.
  bedrock::FileDescriptor directory_;
  mutable FilePool files_;
  Functions functions_;
  std::string version_;
  mutable PartCache parts_{kParts};

  // Of what is opened for kServe.
  mutable ReadOrder order_;
  // Objects that were made by a function that keeps its work, so that ten
  // thousand files of one solid archive are not ten thousand times the work of
  // the last. Each may have a decoder's memory and a file as large as it is.
  // Empty at the beginning and the end of each call that changes the store:
  // what was made of removed bytes, or by a recipe that was not taken, is not
  // used again. Those of kProve are not checked on each read, so kServe never
  // finds them. Any other object that is made by a recipe is here for as long
  // as somebody has it, so that many slices of one are not each made from their
  // own. It goes first, as they read the rest of the store.
  mutable KeptObjects kept_{4};
};

}  // namespace refold

#endif  // REFOLD_STORE_H_
