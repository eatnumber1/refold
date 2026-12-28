// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Turns files into recipes: each file as a list of pieces, some made from
// objects that the store has and some kept as they are.
#ifndef REFOLD_PLANNER_H_
#define REFOLD_PLANNER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/join_function.h"
#include "refold/opened_objects.h"
#include "refold/store.h"

namespace refold {

// How a piece is made of objects that are in the store or in the same plan.
struct Making {
  // Not null. It outlives the plan.
  const Function *absl_nullable function = nullptr;
  std::string parameters;
  std::vector<ObjectId> inputs;
};

// How the store is told so. `original` is what is to come out, and outlives it.
Conversion ConversionOf(const ObjectId &object, const Bytes &original,
                        const Making &making);

struct PlannedPiece {
  uint64_t size = 0;
  // Without one the piece's own bytes are stored.
  std::optional<Making> making;
};

// For a trial: makes each piece of `file` that has a making, from `objects`
// instead of a store, and compares it byte for byte. Returns how many bytes
// that was. kDataLoss, or the error of the making, for a piece that comes out
// wrong. kInvalidArgument if the pieces do not cover the file exactly, or an
// input is not in `objects`. A commit does more: it reads what the disk has.
absl::StatusOr<uint64_t> TryPieces(
    const Bytes &file, std::span<const PlannedPiece> pieces,
    const absl::flat_hash_map<ObjectId, const Bytes *absl_nonnull> &objects);

// One plan, of any number of files that may share what they are made from.
// Each file must outlive it, or the Commit of its plan.
class Planner {
 public:
  // `store` must outlive it.
  explicit Planner(Store &store) : store_(store) {}

  // Plans `file` as `pieces`, which cover it in their order, and returns its
  // id. It stores the pieces that are kept as they are at once: if the plan is
  // never committed, they are left over. kInvalidArgument if the pieces do not
  // cover the file exactly. After an error the plan is as it was.
  absl::StatusOr<ObjectId> Add(const Bytes &file,
                               std::span<const PlannedPiece> pieces);

  // Has the store prove and take the plan, as a whole or not at all, and begins
  // a new one.
  absl::Status Commit();

 private:
  Store &store_;
  const std::unique_ptr<const Function> join_ = JoinFunction();
  // The pieces of the files.
  std::optional<OpenedObjects> pieces_{std::in_place};
  std::vector<Conversion> plan_;
  // Of two pieces with the same bytes, one recipe is enough.
  absl::flat_hash_set<ObjectId> planned_;
};

}  // namespace refold

#endif  // REFOLD_PLANNER_H_
