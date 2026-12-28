// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_plan.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/sound_pack.h"
#include "refold/sound_writer.h"

namespace refold {

absl::StatusOr<ObjectPlan> PlanSound(const std::shared_ptr<const Bytes> &sound,
                                     size_t channels, Mode mode,
                                     const std::shared_ptr<Scratch> &scratch) {
  // The music of old games repeats itself more often than a record can say.
  uint64_t size = sound->size();
  ObjectPlan packed(scratch);
  RETURN_IF_ERROR(packed.Pack(sound, std::span(&size, 1)).status());
  bool is_deep = mode == Mode::kDeep;
  bool is_written = false;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> record,
      scratch->MakeFile(
          [&](const bedrock::FileDescriptor &out) -> absl::Status {
            ASSIGN_OR_RETURN(
                is_written,
                WriteSound(is_deep ? kDeepSound : SoundPackOptions{}, *sound,
                           channels, out));
            return absl::OkStatus();
          }));
  if (!is_written) return packed;
  ObjectPlan recorded(scratch);
  ASSIGN_OR_RETURN(ObjectId record_id, recorded.Keep(std::move(record)));
  RETURN_IF_ERROR(
      recorded
          .Make({.function = is_deep ? DeepSoundFunction() : SoundFunction(),
                 .parameters = "",
                 .inputs = {record_id}},
                sound)
          .status());
  if (recorded.stored_bytes() < packed.stored_bytes()) return recorded;
  return packed;
}

}  // namespace refold
