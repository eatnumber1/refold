// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes a Deflate stream apart into what it unpacks to and small records of the
// choices that its packer made, and makes the same bytes again from them
// (DESIGN.md, "Recompression"). A stream is a list of runs, and each run can be
// made without those before it, from the last 32 KiB of what they unpack to.
#ifndef REFOLD_DEFLATE_RUN_H_
#define REFOLD_DEFLATE_RUN_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// How far back a match reaches: what a run needs of the bytes before it.
inline constexpr size_t kDeflateWindow = size_t{1} << 15;

// Some blocks of a stream. `packed_size` counts the whole bytes that the run
// makes: the bits after them, up to the end of its last block, are in the
// record of the next run.
struct DeflateRun {
  uint64_t unpacked_size = 0;
  uint64_t packed_size = 0;
  std::string record = {};
  // How much is searched for matches to make it again: places that are tried,
  // and bytes that are compared there. The start of a run counts as 1,000, so
  // that many short ones are not taken for little work.
  uint64_t searched = 0;
};

struct SplitStream {
  // How much of the stream the runs make, and what that unpacks to.
  uint64_t packed_size = 0;
  uint64_t unpacked_size = 0;
  // Ok if the runs are the whole stream, up to the end that it says itself. If
  // not, why they end where they do: at the last block that can be decoded.
  absl::Status rest;
};

// `run` gets the runs in their order, each with the bytes that it unpacks to.
// Each was made again and compared before that. A run has about 256 KiB of
// them, or more if the blocks of the stream are longer. What is damaged is no
// error, only bytes that cannot be read are, and what `run` returns.
using RunVisitor = absl::FunctionRef<absl::Status(
    DeflateRun run, std::span<const uint8_t> unpacked)>;
absl::StatusOr<SplitStream> SplitDeflate(const Bytes &packed, RunVisitor run);

// The packed bytes of a run, from its record and `unpacked`, which has the
// run's bytes and before them those of its stream: `window` of them, which is
// kDeflateWindow or all that there are.
//
// Both have to be what SplitDeflate gave, which the caller must have checked by
// a hash: preflate is not safe to use on others.
absl::StatusOr<std::vector<uint8_t>> RebuildRun(
    std::span<const uint8_t> unpacked, size_t window, std::string_view record);

}  // namespace refold

#endif  // REFOLD_DEFLATE_RUN_H_
