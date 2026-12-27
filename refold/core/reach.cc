// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/reach.h"

#include <span>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/reach_step.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

struct SeenObjects {
  absl::flat_hash_set<ObjectId> seen;
  std::vector<ObjectId> later;

  bool Add(const ObjectId &id) { return seen.insert(id).second; }
  void LookAtLater(const ObjectId &id) { later.push_back(id); }
};

}  // namespace

absl::StatusOr<bool> Reaches(
    std::span<const ObjectId> from, const ObjectId &target,
    absl::FunctionRef<absl::StatusOr<std::vector<ObjectId>>(const ObjectId &)>
        inputs_of) {
  SeenObjects objects;
  for (const ObjectId &id : from) {
    if (ComeUpon(objects, id, target)) return true;
  }
  while (!objects.later.empty()) {
    ObjectId next = objects.later.back();
    objects.later.pop_back();
    ASSIGN_OR_RETURN(std::vector<ObjectId> inputs, inputs_of(next));
    for (const ObjectId &id : inputs) {
      if (ComeUpon(objects, id, target)) return true;
    }
  }
  return false;
}

}  // namespace refold
