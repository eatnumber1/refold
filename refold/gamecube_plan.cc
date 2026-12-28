// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_plan.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/text_bytes.h"

namespace refold {
namespace {

// Packs all of it as one group.
absl::StatusOr<ObjectId> Pack(ObjectPlan &plan,
                              std::unique_ptr<const Bytes> bytes) {
  std::array groups = {bytes->size()};
  return plan.Pack(plan.scratch().objects().Add(std::move(bytes)), groups);
}

absl::StatusOr<bool> IsImage(const Bytes &file) {
  std::array<uint8_t, kGameCubeHeaderBytes> front{};
  if (file.size() < front.size()) return false;
  RETURN_IF_ERROR(file.ReadAt(0, front));
  return IsGameCubeDisc(front);
}

// Whether it was planned: a strange image is not.
absl::StatusOr<bool> PlanImage(ObjectPlan &plan, const Bytes &image,
                               GameCubeFacts &facts) {
  absl::StatusOr<SplitDisc> split = SplitGameCubeDisc(image);
  if (absl::IsInvalidArgument(split.status())) return false;
  RETURN_IF_ERROR(split.status());
  std::vector<ObjectId> inputs;
  ASSIGN_OR_RETURN(
      inputs.emplace_back(),
      Pack(plan, std::make_unique<TextBytes>(std::move(split->map))));
  for (std::unique_ptr<const Bytes> &part : split->data) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Pack(plan, std::move(part)));
  }
  RETURN_IF_ERROR(
      plan.Make({.function = plan.scratch().Keep(GameCubeDiscFunction()),
                 .parameters = "",
                 .inputs = std::move(inputs)},
                image)
          .status());
  ++facts.discs;
  facts.padding_bytes += split->padding_bytes;
  facts.filled_bytes += split->filled_bytes;
  return true;
}

// nullopt for a GCZ that cannot be planned.
absl::StatusOr<std::optional<ObjectPlan>> PlanGcz(const Bytes &file,
                                                  Scratch &scratch,
                                                  GameCubeFacts &facts) {
  absl::StatusOr<std::unique_ptr<const Bytes>> opened = OpenGczImage(file);
  if (absl::IsInvalidArgument(opened.status())) return std::nullopt;
  RETURN_IF_ERROR(opened.status());
  ASSIGN_OR_RETURN(bool is_image, IsImage(**opened));
  if (!is_image || !scratch.TakeUnpacked((*opened)->size())) {
    return std::nullopt;
  }
  // Only now: it keeps a block at hand, which may have 4 MiB for a file of a
  // few bytes.
  const Bytes &image = scratch.objects().Add(*std::move(opened));
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(bool is_planned, PlanImage(plan, image, facts));
  if (!is_planned) return std::nullopt;
  ASSIGN_OR_RETURN(SplitGczFile split, SplitGcz(file, image));
  ASSIGN_OR_RETURN(ObjectId image_id, IdOf(image));
  std::vector<ObjectId> inputs = {image_id};
  ASSIGN_OR_RETURN(
      inputs.emplace_back(),
      Pack(plan, std::make_unique<TextBytes>(std::move(split.record))));
  if (split.rest != nullptr) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Pack(plan, std::move(split.rest)));
  }
  RETURN_IF_ERROR(plan.Make({.function = scratch.Keep(GczFunction()),
                             .parameters = "",
                             .inputs = std::move(inputs)},
                            file)
                      .status());
  ++facts.gczs;
  facts.gcz_blocks += split.blocks;
  facts.kept_gcz_blocks += split.rest_blocks;
  return plan;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanGameCube(const Bytes &file,
                                                       Scratch &scratch,
                                                       GameCubeFacts &facts) {
  std::array<uint8_t, kGczHeaderBytes> front{};
  if (file.size() < front.size()) return std::nullopt;
  RETURN_IF_ERROR(file.ReadAt(0, front));
  if (IsGcz(front)) {
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                     PlanGcz(file, scratch, facts));
    if (!plan.has_value()) ++facts.unplanned;
    return plan;
  }
  ASSIGN_OR_RETURN(bool is_image, IsImage(file));
  if (!is_image) return std::nullopt;
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(bool is_planned, PlanImage(plan, file, facts));
  if (!is_planned) {
    ++facts.unplanned;
    return std::nullopt;
  }
  return plan;
}

}  // namespace refold
