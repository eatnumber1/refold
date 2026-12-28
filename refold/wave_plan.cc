// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/wave_plan.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/sound_model.h"
#include "refold/sound_pack.h"
#include "refold/wave_file.h"

namespace refold {

absl::StatusOr<std::optional<ObjectPlan>> PlanWave(const Bytes &file,
                                                   Scratch &scratch,
                                                   ContainerPlanner plan_sound,
                                                   WaveFacts &facts) {
  ASSIGN_OR_RETURN(std::optional<WaveSamples> samples, FindWaveSamples(file));
  if (!samples.has_value() || samples->bits != 8 * kSoundSampleBytes ||
      samples->channels == 0 || samples->channels > kMostSoundChannels) {
    return std::nullopt;
  }
  uint64_t size =
      samples->size - samples->size % (samples->channels * kSoundSampleBytes);
  if (size == 0) return std::nullopt;
  std::array<Content, 3> contents;
  ASSIGN_OR_RETURN(contents[0].bytes,
                   scratch.objects().AddSlice(file, 0, samples->offset));
  ASSIGN_OR_RETURN(contents[1].bytes,
                   scratch.objects().AddSlice(file, samples->offset, size));
  contents[1].sound_channels = samples->channels;
  uint64_t end = samples->offset + size;
  ASSIGN_OR_RETURN(contents[2].bytes,
                   scratch.objects().AddSlice(file, end, file.size() - end));
  ObjectPlan plan(scratch);
  RETURN_IF_ERROR(
      PlanContents(plan, contents,
                   [&](std::span<const Content> inner)
                       -> absl::StatusOr<std::optional<ObjectPlan>> {
                     if (inner[0].sound_channels == 0) return std::nullopt;
                     return plan_sound(inner);
                   })
          .status());
  ++facts.files;
  facts.sample_bytes += size;
  return plan;
}

}  // namespace refold
