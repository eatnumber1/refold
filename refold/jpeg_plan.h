// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a file with JPEG pictures as the rest of it and a record of their scans
// (refold/jpeg_pack.h), and of how some had several (refold/jpeg_scans.h).
#ifndef REFOLD_JPEG_PLAN_H_
#define REFOLD_JPEG_PLAN_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

struct JpegFacts {
  uint64_t files = 0;
  // As in JpegPackFacts. The records of those with several scans count too.
  uint64_t pictures = 0;
  uint64_t scan_bytes = 0;
  uint64_t record_bytes = 0;
};

// The plan makes the object that has the bytes of `file`. Whether that is any
// smaller is for the caller to look at. nullopt if no picture is found that a
// record can have, or if the records save next to nothing of the file, as of a
// film with a picture of its cover: all reads would go through them. `scratch`
// is as in ObjectPlan, and `plan_inner` plans the rest.
absl::StatusOr<std::optional<ObjectPlan>> PlanJpeg(const Bytes &file,
                                                   Scratch &scratch,
                                                   ContainerPlanner plan_inner,
                                                   JpegFacts &facts);

}  // namespace refold

#endif  // REFOLD_JPEG_PLAN_H_
