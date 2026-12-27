// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/container_plan.h"

#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/zip_plan.h"

namespace refold {
namespace {

// How deep containers inside containers are planned. Each level reads all the
// bytes of the one above it again.
constexpr int kMostDepth = 8;

absl::StatusOr<std::optional<ObjectPlan>> PlanAtDepth(
    int depth, const Content &content, const std::shared_ptr<Scratch> &scratch,
    ZipFacts &facts) {
  if (depth > kMostDepth) return std::nullopt;
  auto plan_inner = [&](const Content &inner) {
    return PlanAtDepth(depth + 1, inner, scratch, facts);
  };
  return PlanZip(content.bytes, scratch, plan_inner, facts);
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanContainer(
    const Content &content, const std::shared_ptr<Scratch> &scratch,
    ZipFacts &facts) {
  return PlanAtDepth(0, content, scratch, facts);
}

}  // namespace refold
