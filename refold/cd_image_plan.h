// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a raw CD image, whose sheet need not be there, as what its sectors hold
// and what it takes to make the same image of it (cd_image_split.h).
#ifndef REFOLD_CD_IMAGE_PLAN_H_
#define REFOLD_CD_IMAGE_PLAN_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Of a file and of the containers inside it.
struct CdImageFacts {
  uint64_t images = 0;
  uint64_t sectors = 0;
  // Of them, those of sound, and the data sectors that are kept whole, because
  // something in them cannot be computed.
  uint64_t audio_sectors = 0;
  uint64_t whole_sectors = 0;
  // Images that no plan was made for: they have subchannel data between their
  // sectors, or change too often from one kind of sector to another.
  uint64_t unplanned = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. nullopt if it does not begin with a
// data sector, and for an image that counts as unplanned. `plan_inner` plans
// the data of the sectors, if that is a container. `scratch` is as in
// ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanCdImage(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    CdImageFacts &facts);

}  // namespace refold

#endif  // REFOLD_CD_IMAGE_PLAN_H_
