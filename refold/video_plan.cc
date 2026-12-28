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
#include "refold/h265_pack.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/slice_chunks.h"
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
  const Function *function = nullptr;
  WrittenSlices written;
  const Bytes *rest = nullptr;
  const Bytes *record = nullptr;

  uint64_t size() const { return written.rest + written.record; }
};

// Of H264PackWriter or H265PackWriter, with its options.
template <class Writer, class Options>
absl::StatusOr<PackedVideo> Pack(const Bytes &file, Scratch &scratch,
                                 std::unique_ptr<const Function> function,
                                 const Options &options) {
  PackedVideo packed;
  packed.function = scratch.Keep(std::move(function));
  ASSIGN_OR_RETURN(
      packed.rest,
      scratch.MakeFile(
          [&](const bedrock::FileDescriptor &rest) -> absl::Status {
            ASSIGN_OR_RETURN(
                packed.record,
                scratch.MakeFile(
                    [&](const bedrock::FileDescriptor &record) -> absl::Status {
                      Writer writer(options, rest, record);
                      RETURN_IF_ERROR(PackVideo(file, {}, writer).status());
                      ASSIGN_OR_RETURN(packed.written, writer.Finish());
                      return absl::OkStatus();
                    }));
            return absl::OkStatus();
          }));
  return packed;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanVideo(const Bytes &file,
                                                    Mode mode, Scratch &scratch,
                                                    VideoFacts &facts) {
  std::optional<PackedVideo> best;
  auto take = [&](PackedVideo packed) {
    if (packed.written.slices > 0 &&
        (!best.has_value() || packed.size() < best->size())) {
      best = std::move(packed);
    }
  };
  ASSIGN_OR_RETURN(bool has_h264, HasH264(file));
  if (has_h264) {
    ASSIGN_OR_RETURN(
        PackedVideo packed,
        Pack<H264PackWriter>(file, scratch, H264FastPackFunction(),
                             H264PackOptions{}));
    bool has_slices = packed.written.slices > 0;
    take(std::move(packed));
    if (has_slices && mode == Mode::kDeep) {
      // It knows fewer slices.
      ASSIGN_OR_RETURN(
          PackedVideo deep,
          Pack<H264PackWriter>(
              file, scratch, H264DeepPackFunction(),
              H264PackOptions{.usual_chunk = kUsualDeepChunk,
                              .level = H264Level::kDeep,
                              .table_bits = TableBits(file.size())}));
      take(std::move(deep));
    }
  }
  ASSIGN_OR_RETURN(bool has_h265, HasH265(file));
  if (has_h265) {
    H265PackOptions options;
    ASSIGN_OR_RETURN(PackedVideo packed,
                     Pack<H265PackWriter>(file, scratch,
                                          H265PackAt(options.level), options));
    take(std::move(packed));
  }
  if (!best.has_value()) return std::nullopt;
  ++facts.files;
  facts.slices += best->written.slices;
  facts.slice_bytes += best->written.slice_bytes;
  facts.record_bytes += best->written.record;
  // The rest is mostly sound, which is packed already.
  ObjectPlan plan(scratch);
  ASSIGN_OR_RETURN(ObjectId rest_id, plan.Keep(*best->rest));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(*best->record));
  RETURN_IF_ERROR(plan.Make({.function = best->function,
                             .parameters = "",
                             .inputs = {rest_id, record_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
