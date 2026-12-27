// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file becomes in the store, before the store has any of it: the objects
// to be kept, and how the others are made from them. So two ways to store the
// same bytes can be compared, and one can be tried without a store.
#ifndef REFOLD_OBJECT_PLAN_H_
#define REFOLD_OBJECT_PLAN_H_

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {

class ObjectPlan {
 public:
  // What is made for the plan lies in `scratch`, which plans may share.
  explicit ObjectPlan(std::shared_ptr<Scratch> scratch)
      : scratch_(std::move(scratch)) {}

  const std::shared_ptr<Scratch> &scratch() const { return scratch_; }

  // Plans to store an object as it is.
  absl::StatusOr<ObjectId> Keep(std::shared_ptr<const Bytes> bytes);
  // Plans to make `original` from objects of the plan. That it comes out right
  // is not looked at before Try or Commit.
  absl::StatusOr<ObjectId> Make(Making making,
                                std::shared_ptr<const Bytes> original);
  // Takes over all of another plan.
  void Add(ObjectPlan other);

  // Whether the plan keeps or makes this object.
  bool Has(const ObjectId &id) const {
    return kept_.contains(id) || made_ids_.contains(id);
  }
  // How many bytes the plan adds to an empty store: of objects that are kept,
  // and of recipes.
  uint64_t stored_bytes() const { return stored_bytes_; }

  // Makes every object that has a recipe from the objects before it, and
  // compares it byte for byte. kDataLoss, or the error of the function, if one
  // comes out wrong.
  absl::Status Try() const;
  // Stores what is kept, and has the store prove and take the recipes, all or
  // none. After an error what was kept is left over.
  absl::Status Commit(Store &store) const;

 private:
  struct Made {
    Making making;
    std::shared_ptr<const Bytes> original;
    Conversion conversion;
  };

  std::shared_ptr<Scratch> scratch_;
  absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>> kept_;
  // Each after what it is made from.
  std::vector<Made> made_;
  // The objects of made_.
  absl::flat_hash_set<ObjectId> made_ids_;
  uint64_t stored_bytes_ = 0;
};

}  // namespace refold

#endif  // REFOLD_OBJECT_PLAN_H_
