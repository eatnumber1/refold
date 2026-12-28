// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Plans a transport stream, or a program stream, as its video, its other
// streams and a record of its headers (refold/transport_pack.h,
// refold/program_stream_pack.h).
#ifndef REFOLD_TRANSPORT_PLAN_H_
#define REFOLD_TRANSPORT_PLAN_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

struct TransportFacts {
  uint64_t files = 0;
  // What the files have besides their streams, and how many bytes the records
  // of it have.
  uint64_t header_bytes = 0;
  uint64_t record_bytes = 0;
};

// The plan makes the object that has the bytes of `file`. Its video, and
// the rest, are planned by `plan_inner`, where that makes them smaller. Whether
// the whole is any smaller is for the caller to look at. nullopt if it is no
// transport stream with video. `scratch` is as in ObjectPlan.
absl::StatusOr<std::optional<ObjectPlan>> PlanTransport(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts);

// The same of a program stream.
absl::StatusOr<std::optional<ObjectPlan>> PlanProgramStream(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    TransportFacts &facts);

}  // namespace refold

#endif  // REFOLD_TRANSPORT_PLAN_H_
