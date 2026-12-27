// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Knows every kind of container that can be stored as its contents. A new kind
// is added here, and is then found inside every other kind too.
#ifndef REFOLD_CONTAINER_PLAN_H_
#define REFOLD_CONTAINER_PLAN_H_

#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/zip_plan.h"

namespace refold {

// Plans `content` in the way of its kind, which its bytes say. The plan makes
// the object that has them. Whether it is any smaller is for the caller to look
// at. nullopt if it is of no kind that is known. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanContainer(
    const Content &content, const std::shared_ptr<Scratch> &scratch,
    ZipFacts &facts);

}  // namespace refold

#endif  // REFOLD_CONTAINER_PLAN_H_
