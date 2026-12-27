// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_plan.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/gamecube_disc.h"
#include "refold/gcz.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

// Plans an object of its own, packed if that makes it smaller.
absl::StatusOr<ObjectId> Pack(ObjectPlan &plan,
                              std::shared_ptr<const Bytes> bytes) {
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> packed,
      plan.scratch()->MakeFile([&](const bedrock::FileDescriptor &out) {
        return WriteXzBlocks(*bytes, std::array{bytes->size()}, out).status();
      }));
  if (packed->size() >= bytes->size()) return plan.Keep(std::move(bytes));
  ASSIGN_OR_RETURN(ObjectId packed_id, plan.Keep(std::move(packed)));
  return plan.Make(
      {.function = UnxzFunction(), .parameters = "", .inputs = {packed_id}},
      std::move(bytes));
}

class Text : public Bytes {
 public:
  explicit Text(std::string text) : text_(std::move(text)) {}

  uint64_t size() const override { return text_.size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(text_.size(), offset, out.size()));
    absl::c_copy(std::span(text_).subspan(offset, out.size()), out.begin());
    return absl::OkStatus();
  }

 private:
  std::string text_;
};

absl::StatusOr<bool> IsImage(const Bytes &file) {
  std::array<uint8_t, kGameCubeHeaderBytes> front{};
  if (file.size() < front.size()) return false;
  RETURN_IF_ERROR(file.ReadAt(0, front));
  return IsGameCubeDisc(front);
}

// Whether it was planned: a strange image is not.
absl::StatusOr<bool> PlanImage(ObjectPlan &plan,
                               const std::shared_ptr<const Bytes> &image,
                               GameCubeFacts &facts) {
  absl::StatusOr<SplitDisc> split = SplitGameCubeDisc(image);
  if (absl::IsInvalidArgument(split.status())) return false;
  RETURN_IF_ERROR(split.status());
  std::vector<ObjectId> inputs;
  ASSIGN_OR_RETURN(inputs.emplace_back(),
                   Pack(plan, std::make_shared<Text>(std::move(split->map))));
  for (std::shared_ptr<const Bytes> &part : split->data) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Pack(plan, std::move(part)));
  }
  RETURN_IF_ERROR(plan.Make({.function = GameCubeDiscFunction(),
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
absl::StatusOr<std::optional<ObjectPlan>> PlanGcz(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, GameCubeFacts &facts) {
  absl::StatusOr<std::shared_ptr<const Bytes>> image = OpenGczImage(file);
  if (absl::IsInvalidArgument(image.status())) return std::nullopt;
  RETURN_IF_ERROR(image.status());
  ASSIGN_OR_RETURN(bool is_image, IsImage(**image));
  if (!is_image || !scratch->TakeUnpacked((*image)->size())) {
    return std::nullopt;
  }
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(bool is_planned, PlanImage(plan, *image, facts));
  if (!is_planned) return std::nullopt;
  ASSIGN_OR_RETURN(SplitGczFile split, SplitGcz(file, **image));
  ASSIGN_OR_RETURN(ObjectId image_id, IdOf(**image));
  std::vector<ObjectId> inputs = {image_id};
  ASSIGN_OR_RETURN(inputs.emplace_back(),
                   Pack(plan, std::make_shared<Text>(std::move(split.record))));
  if (split.rest != nullptr) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Pack(plan, std::move(split.rest)));
  }
  RETURN_IF_ERROR(plan.Make({.function = GczFunction(),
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

absl::StatusOr<std::optional<ObjectPlan>> PlanGameCube(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, GameCubeFacts &facts) {
  std::array<uint8_t, kGczHeaderBytes> front{};
  if (file->size() < front.size()) return std::nullopt;
  RETURN_IF_ERROR(file->ReadAt(0, front));
  if (IsGcz(front)) {
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                     PlanGcz(file, scratch, facts));
    if (!plan.has_value()) ++facts.unplanned;
    return plan;
  }
  ASSIGN_OR_RETURN(bool is_image, IsImage(*file));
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
