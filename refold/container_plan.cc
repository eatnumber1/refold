// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/container_plan.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/adpcm_find.h"
#include "refold/adx_find.h"
#include "refold/cd_image_plan.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/deflate_find.h"
#include "refold/gamecube_plan.h"
#include "refold/iso_plan.h"
#include "refold/jpeg_plan.h"
#include "refold/object_plan.h"
#include "refold/rar_plan.h"
#include "refold/raw_photo_plan.h"
#include "refold/scratch.h"
#include "refold/sound_plan.h"
#include "refold/transport_plan.h"
#include "refold/video_plan.h"
#include "refold/wave_plan.h"
#include "refold/zip_plan.h"

namespace refold {
namespace {

// How deep containers inside containers are planned. Each level reads all the
// bytes of the one above it again.
constexpr int kMostDepth = 8;

absl::StatusOr<std::optional<ObjectPlan>> PlanAnyAtDepth(
    int depth, std::span<const Content> volumes, Mode mode, Scratch &scratch,
    ContainerFacts &facts);

absl::StatusOr<std::optional<ObjectPlan>> PlanAtDepth(int depth,
                                                      const Content &content,
                                                      Mode mode,
                                                      Scratch &scratch,
                                                      ContainerFacts &facts) {
  std::optional<Scratch::PackedAbove> above;
  if (content.is_packed_above) above.emplace(scratch);
  if (content.sound_channels != 0) {
    return PlanSound(*content.bytes, content.sound_channels, mode, scratch);
  }
  if (depth > kMostDepth) return std::nullopt;
  auto plan_inner = [&](std::span<const Content> inner) {
    return PlanAnyAtDepth(depth + 1, inner, mode, scratch, facts);
  };
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> cd,
                   PlanCdImage(*content.bytes, scratch, plan_inner, facts.cds));
  if (cd.has_value()) return cd;
  // Its last file may be an archive, which would be found at its end.
  if (!content.has_gaps) {
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> iso,
                     PlanIso(*content.bytes, scratch, plan_inner, facts.isos));
    if (iso.has_value()) {
      facts.is_iso = depth == 0;
      return iso;
    }
  }
  // A rar may have a zip archive at its end, which would be found there.
  uint64_t rars = facts.rars.archives;
  ASSIGN_OR_RETURN(
      std::optional<ObjectPlan> rar,
      PlanRar(std::span(&content.bytes, 1), scratch, plan_inner, facts.rars));
  if (facts.rars.archives != rars) return rar;
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> disc,
                   PlanGameCube(*content.bytes, scratch, facts.gamecube));
  if (disc.has_value()) return disc;
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> zip,
                   PlanZip(*content.bytes, scratch, plan_inner, facts.zips));
  if (zip.has_value()) return zip;
  if (!content.has_gaps) {
    ASSIGN_OR_RETURN(
        std::optional<ObjectPlan> photo,
        PlanRawPhoto(*content.bytes, scratch, plan_inner, facts.photos));
    if (photo.has_value()) return photo;
  }
  ASSIGN_OR_RETURN(
      std::optional<ObjectPlan> transport,
      PlanTransport(*content.bytes, scratch, plan_inner, facts.transports));
  if (transport.has_value()) return transport;
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> program,
                   PlanProgramStream(*content.bytes, scratch, plan_inner,
                                     facts.program_streams));
  if (program.has_value()) return program;
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> wave,
                   PlanWave(*content.bytes, scratch, plan_inner, facts.waves));
  if (wave.has_value()) return wave;
  // What is left when the pictures are gone may be a film.
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> jpeg,
                   PlanJpeg(*content.bytes, scratch, plan_inner, facts.jpegs));
  if (jpeg.has_value()) return jpeg;
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> video,
                   PlanVideo(*content.bytes, mode, scratch, facts.videos));
  if (video.has_value() || depth > 0) return video;
  // Whoever has it in a container looks for these in all of that at once.
  ASSIGN_OR_RETURN(std::vector<FoundDeflate> streams,
                   FindDeflate(*content.bytes, scratch.unpacked_left()));
  ASSIGN_OR_RETURN(std::vector<AdpcmSound> sounds, FindAdpcm(*content.bytes));
  ASSIGN_OR_RETURN(std::vector<AdxSound> of_adx, FindAdx(*content.bytes));
  if (streams.empty() && sounds.empty() && of_adx.empty()) return std::nullopt;
  facts.is_of_parts = true;
  ObjectPlan plan(scratch);
  RETURN_IF_ERROR(
      PlanContents(plan, std::span(&content, 1),
                   [&](std::span<const Content> inner)
                       -> absl::StatusOr<std::optional<ObjectPlan>> {
                     // It was found to be none.
                     if (inner[0].bytes == content.bytes) {
                       return std::nullopt;
                     }
                     return plan_inner(inner);
                   })
          .status());
  return plan;
}

absl::StatusOr<std::optional<ObjectPlan>> PlanAnyAtDepth(
    int depth, std::span<const Content> volumes, Mode mode, Scratch &scratch,
    ContainerFacts &facts) {
  if (volumes.size() == 1) {
    return PlanAtDepth(depth, volumes[0], mode, scratch, facts);
  }
  if (depth > kMostDepth) return std::nullopt;
  std::optional<Scratch::PackedAbove> above;
  if (absl::c_any_of(volumes, [](const Content &volume) {
        return volume.is_packed_above;
      })) {
    above.emplace(scratch);
  }
  std::vector<const Bytes *absl_nonnull> bytes;
  for (const Content &volume : volumes) bytes.push_back(volume.bytes);
  ContainerFacts with_these = facts;
  absl::StatusOr<std::optional<ObjectPlan>> plan = PlanRar(
      bytes, scratch,
      [&](std::span<const Content> inner) {
        return PlanAnyAtDepth(depth + 1, inner, mode, scratch, with_these);
      },
      with_these.rars);
  // One is missing between two others.
  if (absl::IsNotFound(plan.status())) return std::nullopt;
  RETURN_IF_ERROR(plan.status());
  if (!plan->has_value()) return std::nullopt;
  // A member that goes over several stays packed when they are planned alone,
  // and may be smaller so.
  uint64_t alone_bytes = 0;
  for (const Content &volume : volumes) {
    ContainerFacts of_one;
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> alone,
                     PlanAtDepth(depth, volume, mode, scratch, of_one));
    uint64_t size = volume.bytes->size();
    alone_bytes +=
        alone.has_value() ? std::min(alone->stored_bytes(), size) : size;
  }
  if (!(*plan)->IsBetterThan(alone_bytes)) return std::nullopt;
  facts = with_these;
  return plan;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanContainer(const Content &content,
                                                        Mode mode,
                                                        Scratch &scratch,
                                                        ContainerFacts &facts) {
  return PlanAtDepth(0, content, mode, scratch, facts);
}

absl::StatusOr<std::optional<ObjectPlan>> PlanRarVolumes(
    std::span<const Bytes *absl_nonnull const> volumes, Mode mode,
    Scratch &scratch, ContainerFacts &facts) {
  auto plan_inner = [&](std::span<const Content> inner) {
    return PlanAnyAtDepth(1, inner, mode, scratch, facts);
  };
  return PlanRar(volumes, scratch, plan_inner, facts.rars);
}

}  // namespace refold
