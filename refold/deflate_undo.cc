// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_undo.h"

#include <cstdint>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/deflate_run.h"
#include "refold/file_bytes.h"
#include "refold/scratch.h"

namespace refold {

absl::StatusOr<UndoneDeflate> UndoDeflate(
    const Bytes &packed, Scratch &scratch,
    const bedrock::FileDescriptor &contents, uint64_t offset) {
  using Outcome = UndoneDeflate::Outcome;
  // A record that is longer than this share of the packed bytes saves nothing:
  // what the stream unpacks to has to be stored too.
  constexpr uint64_t kLeastSaving = 2;
  // Before so many bytes it is too early to say.
  constexpr uint64_t kTrialBytes = uint64_t{1} << 23;

  UndoneDeflate undone;
  auto is_unpredictable = [&] {
    return undone.record_size > undone.packed_size / kLeastSaving;
  };
  bool is_given_up = false;
  absl::StatusOr<SplitStream> stream = SplitDeflate(
      packed,
      [&](DeflateRun run, std::span<const uint8_t> bytes) -> absl::Status {
        if (!scratch.TakeUnpacked(bytes.size())) {
          undone.outcome = Outcome::kTooLong;
          is_given_up = true;
          return absl::CancelledError();
        }
        RETURN_IF_ERROR(
            WriteBytes(contents, offset + undone.unpacked_size, bytes));
        undone.unpacked_size += run.unpacked_size;
        undone.packed_size += run.packed_size;
        undone.record_size += run.record.size();
        undone.runs.push_back(std::move(run));
        if (undone.packed_size >= kTrialBytes && is_unpredictable()) {
          undone.outcome = Outcome::kUnpredictable;
          is_given_up = true;
          // Any error ends it.
          return absl::CancelledError();
        }
        return absl::OkStatus();
      });
  if (is_given_up) return UndoneDeflate{.outcome = undone.outcome, .runs = {}};
  RETURN_IF_ERROR(stream.status());
  if (undone.unpacked_size == 0) {
    return UndoneDeflate{
        .outcome = stream->rest.ok() ? Outcome::kEmpty : Outcome::kDamaged,
        .runs = {}};
  }
  if (is_unpredictable()) {
    return UndoneDeflate{.outcome = Outcome::kUnpredictable, .runs = {}};
  }
  undone.outcome = stream->rest.ok() ? Outcome::kWhole : Outcome::kCut;
  return undone;
}

}  // namespace refold
