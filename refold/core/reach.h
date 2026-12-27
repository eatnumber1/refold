// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether an object is needed, directly or not, to make others: a recipe whose
// inputs need the object that it makes would be a circle, and that object lost.
#ifndef REFOLD_CORE_REACH_H_
#define REFOLD_CORE_REACH_H_

#include <span>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "refold/core/recipe.h"

namespace refold {

// Whether `target` is one of `from`, or an input of one, and so on.
// `inputs_of` gives the inputs of an object's recipe, none if it has none.
absl::StatusOr<bool> Reaches(
    std::span<const ObjectId> from, const ObjectId &target,
    absl::FunctionRef<absl::StatusOr<std::vector<ObjectId>>(const ObjectId &)>
        inputs_of);

}  // namespace refold

#endif  // REFOLD_CORE_REACH_H_
