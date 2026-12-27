// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measures a block of a 7z archive in one pass over its packed bytes: what
// decoding it whole costs, what an index of checkpoints into it would take
// (DESIGN.md, "Sparse checkpoints for long streams"), and what its members are.
#ifndef REFOLD_MEASURE_H_
#define REFOLD_MEASURE_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/checkpoint_meter.h"
#include "refold/lzma_source.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/zlib_matcher.h"

namespace refold {

struct SpacingReport {
  uint64_t spacing = 0;
  // Of the block's LZMA and LZMA2 streams together: BCJ2 has several.
  IndexSize index;
  // The processor time that decoding the block's output from one multiple of
  // the spacing to the next takes: the median, and the most.
  absl::Duration typical_segment = absl::ZeroDuration();
  absl::Duration worst_segment = absl::ZeroDuration();
};

struct BlockReport {
  // What decoding the block whole costs: the baseline. The time includes the
  // reads of the file, but no measuring.
  uint64_t decoder_memory = 0;
  absl::Duration decode_cpu = absl::ZeroDuration();
  absl::Duration decode_wall = absl::ZeroDuration();
  // The block's bytes that the archive has a CRC-32 for; all of them matched.
  uint64_t checked_bytes = 0;
  // Of its LZMA2 streams together; the longest run is the longest of any.
  Lzma2Resets resets;
  // One for each spacing that the block is longer than, if it has an LZMA or
  // LZMA2 stream; the others need no checkpoint or cannot have a small one.
  std::vector<SpacingReport> spacings;
  std::vector<MemberReport> members;
  // Of the members that are not in `members`, as a list of them all would take
  // too much memory.
  std::vector<MemberCount> more_members;
  // Archives and CD images among those that were too many to look into.
  uint64_t unopened_members = 0;
  // How zlib makes the block again, if it is one Deflate stream and nothing
  // else.
  std::optional<ZlibMatch> zlib;
  // The BLAKE3 of each packed stream, in the order of Block::inputs.
  std::vector<std::string> packed_hashes;
};

struct MeasureOptions {
  std::vector<uint64_t> spacings;
  Spool spool;
  // Must outlive the measuring.
  MemoryBudget *absl_nonnull memory;
  // For each block that is not inside another.
  MemberAllowance limits = {};
  // What is left of them for a block that is; null for one that is not.
  MemberAllowance *absl_nullable allowance = nullptr;
  const bedrock::TerminationFlag *absl_nonnull stop;
};

// Reads each packed byte of `block` once. It waits for its share of the memory
// budget. If compressing checkpoints would take more than the whole budget, it
// leaves that out. kCancelled soon after the flag is set.
absl::StatusOr<BlockReport> MeasureBlock(const bedrock::FileDescriptor &file,
                                         const Block &block,
                                         const MeasureOptions &options);

// The processor time of each stretch of `spacing` bytes, given the time up to
// each multiple of `step` bytes and to the end, `size`.
std::vector<absl::Duration> SegmentTimes(
    std::span<const absl::Duration> time_up_to, uint64_t step, uint64_t size,
    uint64_t spacing);

// A size such as "64MiB", "512KiB", "1GiB" or "4096"; an error for 0.
absl::StatusOr<uint64_t> ParseSize(std::string_view text);

}  // namespace refold

#endif  // REFOLD_MEASURE_H_
