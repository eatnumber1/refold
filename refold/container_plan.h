// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Knows every kind of container that can be stored as its contents. A new kind
// is added here, and is then found inside every other kind too.
#ifndef REFOLD_CONTAINER_PLAN_H_
#define REFOLD_CONTAINER_PLAN_H_

#include <optional>
#include <span>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "refold/cd_image_plan.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/gamecube_plan.h"
#include "refold/iso_plan.h"
#include "refold/jpeg_plan.h"
#include "refold/object_plan.h"
#include "refold/rar_plan.h"
#include "refold/raw_photo_plan.h"
#include "refold/scratch.h"
#include "refold/transport_plan.h"
#include "refold/video_plan.h"
#include "refold/wave_plan.h"
#include "refold/zip_plan.h"

namespace refold {

// Of a container and of those inside it, by their kind.
struct ContainerFacts {
  ZipFacts zips;
  RarFacts rars;
  GameCubeFacts gamecube;
  RawPhotoFacts photos;
  TransportFacts transports;
  TransportFacts program_streams;
  JpegFacts jpegs;
  VideoFacts videos;
  CdImageFacts cds;
  WaveFacts waves;
  IsoFacts isos;
  // Whether the container itself is an ISO 9660 image.
  bool is_iso = false;
  // Whether the container itself is of no kind, and only some of its bytes are
  // stored in another form. The others say what is in those.
  bool is_of_parts = false;
};

// Plans `content` in the way of its kind, which its bytes say. The plan makes
// the object that has them. Whether it is any smaller is for the caller to look
// at. nullopt if it is of no kind that is known. `mode` holds for what is
// inside it too. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanContainer(const Content &content,
                                                        Mode mode,
                                                        Scratch &scratch,
                                                        ContainerFacts &facts);

// The same of the volumes of one rar archive, as PlanRar takes them.
absl::StatusOr<std::optional<ObjectPlan>> PlanRarVolumes(
    std::span<const Bytes *absl_nonnull const> volumes, Mode mode,
    Scratch &scratch, ContainerFacts &facts);

}  // namespace refold

#endif  // REFOLD_CONTAINER_PLAN_H_
