// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_plan.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/cd_image_split.h"
#include "refold/cd_runs.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/text_bytes.h"

namespace refold {

absl::StatusOr<std::optional<ObjectPlan>> PlanCdImage(
    const Bytes &file, Scratch &scratch, ContainerPlanner plan_inner,
    CdImageFacts &facts) {
  std::vector<uint8_t> front(
      static_cast<size_t>(std::min<uint64_t>(file.size(), kCdImageFrontBytes)));
  RETURN_IF_ERROR(file.ReadAt(0, front));
  if (!IsRawCdImage(front)) return std::nullopt;
  absl::StatusOr<SplitCd> split =
      IsPlainCdImage(front)
          ? SplitCdImage(file)
          : absl::InvalidArgumentError("sectors with subchannel data");
  if (absl::IsInvalidArgument(split.status())) {
    ++facts.unplanned;
    return std::nullopt;
  }
  RETURN_IF_ERROR(split.status());

  ObjectPlan plan(scratch);
  std::array groups = {uint64_t{split->record.size()}};
  std::vector<ObjectId> inputs;
  ASSIGN_OR_RETURN(inputs.emplace_back(),
                   plan.Pack(scratch.objects().Add(std::make_unique<TextBytes>(
                                 std::move(split->record))),
                             groups));
  scratch.objects().Add(std::move(split->all_streams));
  // Each is an object of its own: sectors of two kinds may alternate, and a
  // reader then needs a block of each at once.
  for (size_t i = 0; i < kCdStreams; ++i) {
    if (split->streams[i] == nullptr) continue;
    auto stream = static_cast<CdStream>(i);
    Content content = {
        .name = "",
        .bytes = &scratch.objects().Add(std::move(split->streams[i])),
        .sound_channels = stream == CdStream::kAudio ? 2U : 0U,
        .has_gaps = split->data_has_gaps};
    ASSIGN_OR_RETURN(
        inputs.emplace_back(),
        PlanContents(plan, std::span(&content, 1),
                     [&](std::span<const Content> inner)
                         -> absl::StatusOr<std::optional<ObjectPlan>> {
                       if (stream != CdStream::kData &&
                           stream != CdStream::kAudio) {
                         return std::nullopt;
                       }
                       return plan_inner(inner);
                     }));
  }
  RETURN_IF_ERROR(plan.Make({.function = scratch.Keep(CdImageFunction()),
                             .parameters = "",
                             .inputs = std::move(inputs)},
                            file)
                      .status());
  ++facts.images;
  facts.sectors += split->sectors;
  facts.audio_sectors += split->audio_sectors;
  facts.whole_sectors += split->whole_sectors;
  return plan;
}

}  // namespace refold
