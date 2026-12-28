// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file becomes in the store, before the store has any of it: the objects
// to be kept, and how the others are made from them. So two ways to store the
// same bytes can be compared, and one can be tried without a store.
#ifndef REFOLD_OBJECT_PLAN_H_
#define REFOLD_OBJECT_PLAN_H_

#include <cstdint>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/planner.h"
#include "refold/read_limits.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {

class ObjectPlan {
 public:
  // What is made for the plan is in `scratch`, which plans may share. That, and
  // all the bytes that the plan is given, outlive it.
  explicit ObjectPlan(Scratch &scratch) : scratch_(&scratch) {}

  Scratch &scratch() const { return *scratch_; }

  // Plans to store an object as it is.
  absl::StatusOr<ObjectId> Keep(const Bytes &bytes);
  // Plans to make `original` from objects of the plan. That it comes out right
  // is not looked at before Try or Commit. If its recipe would be longer than
  // kMostRecipeBytes, it is kept as it is.
  absl::StatusOr<ObjectId> Make(Making making, const Bytes &original);
  // The same by "gather" (refold/archive_functions.h). If there are more parts
  // than one recipe may have, some make an object each, and those are joined.
  absl::StatusOr<ObjectId> Gather(std::span<const GatheredPart> parts,
                                  const std::vector<ObjectId> &inputs,
                                  const Bytes &original);
  // Plans an object of its own, packed if that makes it smaller. For `groups`
  // see WriteXzBlocks; what was packed before keeps the groups that it had. If
  // the scratch is for the deep archive, it is also packed by WriteGeneralPack,
  // and the smaller one is taken.
  absl::StatusOr<ObjectId> Pack(const Bytes &bytes,
                                std::span<const uint64_t> groups);
  // Takes over all of another plan.
  void Add(ObjectPlan other);

  // Whether the plan keeps or makes this object.
  bool Has(const ObjectId &id) const {
    return kept_.contains(id) || made_ids_.contains(id);
  }
  // By a recipe.
  bool Makes(const ObjectId &id) const { return made_ids_.contains(id); }
  // How many bytes the plan adds to an empty store: of objects that are kept,
  // and of recipes.
  uint64_t stored_bytes() const { return stored_bytes_; }
  // Notes that this object of the plan is a whole file, which another archive
  // may have too.
  void NoteSharable(const ObjectId &id) { sharable_.insert(id); }
  bool HasSharableBesides(const ObjectId &id) const {
    return sharable_.size() > (sharable_.contains(id) ? 1 : 0);
  }
  // Whether to take the plan, and not to store in `bytes` what it makes. One
  // with a sharable object is better even if it takes up to a thousandth more.
  bool IsBetterThan(uint64_t bytes) const;

  struct Part {
    ObjectId id;
    // Whether it is made by a recipe, and not kept as it is.
    bool is_made = false;
    // Whether that is by a function of the deep archive.
    bool is_made_deep = false;
    uint64_t size = 0;
    // What the store would have for it alone, with its hashes.
    uint64_t stored_bytes = 0;
    std::vector<ObjectId> inputs;
  };
  // All objects of the plan: in no order those that are kept, and then the
  // others, each after what it is made from.
  std::vector<Part> Parts() const;

  // The plan of `roots`, which this has, and of what they need. What would make
  // a read of them take longer than the limits is packed in short blocks or, if
  // that is what takes long, kept as it is. Of a deep plan nothing changes.
  absl::StatusOr<ObjectPlan> WithinLimits(std::span<const ObjectId> roots,
                                          const ReadLimits &limits) const;
  // Whether that changed anything: with other limits it might be smaller.
  bool IsHeldBack() const { return is_held_back_; }

  // Makes every object that has a recipe from the objects before it, and
  // compares it byte for byte. kDataLoss, or the error of the function, if one
  // comes out wrong.
  absl::Status Try() const;
  // Which of the objects that are kept are made from one that the plan makes,
  // by the recipes that `inputs_of` tells of. The plan would close a circle
  // with such a recipe.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> MadeFromPlanned(
      absl::FunctionRef<absl::StatusOr<std::vector<ObjectId>>(const ObjectId &)>
          inputs_of) const;
  // Stores what is kept, and has the store prove and take the recipes, all or
  // none. Before that, the objects of MadeFromPlanned lose their recipes in the
  // store. After an error what was kept is left over.
  absl::Status Commit(Store &store) const;
  // The same, but if what fails is the plan and not the store, the store gets
  // `instead`, and `fault` says what was wrong: a function of refold is.
  absl::Status CommitOr(const ObjectPlan &instead, Store &store,
                        absl::Status &fault) const;

 private:
  // As Pack. `way` says which groups they are to scratch_->packed().
  absl::StatusOr<ObjectId> PackAs(std::string_view way, const Bytes &bytes,
                                  std::span<const uint64_t> groups);
  // What `write` packs the object to in this way, unless it is known.
  absl::StatusOr<const Bytes *absl_nonnull> PackFor(
      std::string_view way, const ObjectId &id, const Bytes &bytes,
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write);

  struct Made {
    Making making;
    Conversion conversion;
  };

  // Those of its objects that `roots` need, but the ones in `packed` packed.
  absl::StatusOr<ObjectPlan> Without(
      std::span<const ObjectId> roots,
      const absl::flat_hash_set<ObjectId> &packed) const;

  Scratch *absl_nonnull scratch_;
  absl::flat_hash_map<ObjectId, const Bytes *absl_nonnull> kept_;
  // Each after what it is made from.
  std::vector<Made> made_;
  // The objects of made_.
  absl::flat_hash_set<ObjectId> made_ids_;
  uint64_t stored_bytes_ = 0;
  absl::flat_hash_set<ObjectId> sharable_;
  // What Without packed.
  absl::flat_hash_set<ObjectId> short_;
  bool is_held_back_ = false;
};

}  // namespace refold

#endif  // REFOLD_OBJECT_PLAN_H_
