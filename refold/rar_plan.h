// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a rar archive as its contents, each stored in the best form for what it
// is, and what it takes to make the same archive of them (DESIGN.md,
// "Recompression").
#ifndef REFOLD_RAR_PLAN_H_
#define REFOLD_RAR_PLAN_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Of an archive and of those inside it.
struct RarFacts {
  uint64_t archives = 0;
  // Those that stay as they are: their headers are encrypted, or damaged.
  uint64_t unreadable_archives = 0;
  // Without directories and empty files.
  uint64_t members = 0;
  uint64_t stored_members = 0;
  // Those that are made again from what they unpack to.
  uint64_t rebuilt_members = 0;
  // Those that stay packed, with the solid ones that need them: because all
  // would unpack to more than Scratch::TakeUnpacked allows, because their
  // packer made choices that refold has no way to store, because they are
  // damaged, and because they are encrypted, not whole, or not packed by RAR
  // 3 or 4.
  uint64_t too_long_members = 0;
  uint64_t unpredictable_members = 0;
  uint64_t damaged_members = 0;
  uint64_t other_members = 0;
  // Of the rebuilt members: their packed bytes, and the records' size.
  uint64_t rebuilt_bytes = 0;
  uint64_t record_bytes = 0;
};

// The plan makes the objects that have the bytes of `volumes`, which are those
// of one archive in their order, or some that follow one another. Whether that
// is any smaller is for the caller to look at. nullopt if the first is no rar
// archive, or if nothing in it can be unpacked. kNotFound if a volume is
// missing between two others. `plan_inner` plans the containers among the
// contents. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanRar(
    std::span<const std::shared_ptr<const Bytes>> volumes,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    RarFacts &facts);

}  // namespace refold

#endif  // REFOLD_RAR_PLAN_H_
