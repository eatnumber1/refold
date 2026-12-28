// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/video_plan.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/h264_pack.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/video_pack.h"

namespace refold {

namespace {

// To begin anew costs the deep archive some 30 kB, and what makes a chunk has
// all of it in memory.
constexpr size_t kUsualDeepChunk = 64'000'000;

// For the deep archive, 64 to 128 bytes of memory for each byte of a chunk, and
// at most 1 GiB. Of 8 MB of video, 256 MiB took 0.04% more than 1 GiB did.
uint32_t TableBits(uint64_t file_size) {
  uint64_t chunk = std::min<uint64_t>(file_size, kUsualDeepChunk);
  return std::clamp(static_cast<uint32_t>(std::bit_width(4 * chunk)),
                    H264PackOptions::kFewestTableBits,
                    H264PackOptions::kMostTableBits);
}

// The two files that a video is made from.
struct PackedVideo {
  H264PackWriter::Written written;
  std::shared_ptr<const Bytes> rest;
  std::shared_ptr<const Bytes> record;

  uint64_t size() const { return written.rest + written.record; }
};

absl::StatusOr<PackedVideo> Pack(const Bytes &file, Scratch &scratch,
                                 const H264PackOptions &options) {
  PackedVideo packed;
  ASSIGN_OR_RETURN(
      packed.rest,
      scratch.MakeFile(
          [&](const bedrock::FileDescriptor &rest) -> absl::Status {
            ASSIGN_OR_RETURN(
                packed.record,
                scratch.MakeFile(
                    [&](const bedrock::FileDescriptor &record) -> absl::Status {
                      H264PackWriter writer(options, rest, record);
                      RETURN_IF_ERROR(PackVideo(file, {}, writer).status());
                      ASSIGN_OR_RETURN(packed.written, writer.Finish());
                      return absl::OkStatus();
                    }));
            return absl::OkStatus();
          }));
  return packed;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanVideo(
    const std::shared_ptr<const Bytes> &file, Mode mode,
    const std::shared_ptr<Scratch> &scratch, VideoFacts &facts) {
  ASSIGN_OR_RETURN(bool has_h264, HasH264(*file));
  if (!has_h264) return std::nullopt;
  std::shared_ptr<const Function> function = H264PackFunction();
  ASSIGN_OR_RETURN(PackedVideo packed, Pack(*file, *scratch, {}));
  if (packed.written.slices == 0) return std::nullopt;
  if (mode == Mode::kDeep) {
    // It knows fewer slices.
    ASSIGN_OR_RETURN(PackedVideo deep,
                     Pack(*file, *scratch,
                          {.usual_chunk = kUsualDeepChunk,
                           .is_deep = true,
                           .table_bits = TableBits(file->size())}));
    if (deep.size() < packed.size()) {
      packed = std::move(deep);
      function = H264DeepPackFunction();
    }
  }
  ++facts.files;
  facts.slices += packed.written.slices;
  facts.slice_bytes += packed.written.slice_bytes;
  facts.record_bytes += packed.written.record;
  // The rest is mostly sound, which is packed already.
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(ObjectId rest_id, plan.Keep(packed.rest));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(packed.record));
  RETURN_IF_ERROR(plan.Make({.function = function,
                             .parameters = "",
                             .inputs = {rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
