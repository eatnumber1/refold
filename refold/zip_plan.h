// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a zip archive as its contents, each stored in the best form for what it
// is, and what it takes to make the same archive of them (DESIGN.md,
// "Recompression").
#ifndef REFOLD_ZIP_PLAN_H_
#define REFOLD_ZIP_PLAN_H_

#include <cstdint>
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Of an archive and of those inside it.
struct ZipFacts {
  uint64_t archives = 0;
  // Those whose directory could not be read.
  uint64_t without_directory = 0;
  uint64_t members = 0;
  uint64_t stored_members = 0;
  // The Deflate members that are made again from what they unpack to, and
  // those of them that are so only up to where they are damaged.
  uint64_t rebuilt_members = 0;
  uint64_t cut_members = 0;
  // Those that stay packed: because all would unpack to more than
  // Scratch::TakeUnpacked allows, because the record of their packer's choices
  // would be too large, because nothing of them can be unpacked, and because
  // they are packed in another way or encrypted.
  uint64_t too_long_members = 0;
  uint64_t unpredictable_members = 0;
  uint64_t damaged_members = 0;
  uint64_t other_members = 0;
  // Of the rebuilt members: their packed bytes, and the records' size.
  uint64_t rebuilt_bytes = 0;
  uint64_t record_bytes = 0;
};

// The plan makes the object that has the bytes of `zip`. Whether that is any
// smaller than `zip` is for the caller to look at. nullopt if it is no zip
// archive, or one in which nothing can be unpacked. `plan_inner` plans
// the containers among its contents. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanZip(const Bytes &zip,
                                                  Scratch &scratch,
                                                  ContainerPlanner plan_inner,
                                                  ZipFacts &facts);

}  // namespace refold

#endif  // REFOLD_ZIP_PLAN_H_
