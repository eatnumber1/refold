// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Chooses how the contents of a container are stored: each in the best form for
// what it is (DESIGN.md, "Recompression").
#ifndef REFOLD_CONTENTS_H_
#define REFOLD_CONTENTS_H_

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"

namespace refold {

// Whether a file of this name describes a disc: .cue, .gdi or .ccd.
bool IsSheet(std::string_view name);

struct Content {
  // With its directories, as the container has it. It says which files are
  // those of one disc, and which are like each other. It need not be unique.
  std::string name;
  std::shared_ptr<const Bytes> bytes;
};

// Plans one of the contents that is a container itself, in a plan of its own.
// Whether that is any smaller is not its concern. nullopt if it is none.
using ContainerPlanner =
    absl::FunctionRef<absl::StatusOr<std::optional<ObjectPlan>>(
        const Content &content)>;

// Plans the object that has all the contents, one after another, and returns
// its id. The CD images whose sheets are among them become CHDs, containers are
// planned by `plan_container` where that makes them smaller, and the rest is
// packed together, like beside like.
absl::StatusOr<ObjectId> PlanContents(ObjectPlan &plan,
                                      std::span<const Content> contents,
                                      ContainerPlanner plan_container);

}  // namespace refold

#endif  // REFOLD_CONTENTS_H_
