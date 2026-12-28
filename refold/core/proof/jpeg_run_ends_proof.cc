// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where a run of blocks ends (refold/jpeg_run_ends.h).
//
// Claim: the length that sums and a search find is what the library counts,
// block after block. Proved for 3 blocks in a row, anywhere in a scan, with any
// bits, any limit, and restarts after 0, 2 or 3 blocks. For 4 crux was not done
// in 4 minutes. That a longer list makes no difference is taken for granted,
// and jpeg_scans_test.cc compares some with files of the library. A mistake
// loses no data: a chunk is stored as it was if it does not come out again.
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/jpeg_run_ends.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

constexpr size_t kBlocks = 3;
// More blocks than a picture has.
constexpr uint32_t kManyBlocks = 1U << 30;

uint32_t AnyNumber32() { return static_cast<uint32_t>(AnyNumber()); }

// Each block has the end that the one behind it has, if none is before that.
void ProveEnds(uint32_t restart_interval) {
  JpegRunBlocks blocks = {.begin = AnyNumber32(),
                          .scan_end = AnyNumber32(),
                          .restart_interval = restart_interval};
  Assume(blocks.scan_end < kManyBlocks);
  Assume(blocks.begin < blocks.scan_end);
  std::array<uint32_t, kBlocks> was_new = {};
  for (size_t i = 0; i < kBlocks; ++i) was_new[i] = AnyNumber32();
  std::array<uint32_t, kBlocks> ends = was_new;
  FindJpegRunEnds(blocks, ends);

  for (size_t i = 0; i < kBlocks; ++i) {
    uint32_t next = blocks.begin + static_cast<uint32_t>(i) + 1;
    bool is_restart = restart_interval != 0 && next % restart_interval == 0;
    bool is_end = (was_new[i] != 0) | (next == blocks.scan_end) | is_restart;
    uint32_t behind = i + 1 < kBlocks ? ends[i + 1] : 0;
    Check(ends[i] == (is_end ? next : behind), "end");
  }
}

void ProveLength(size_t index) {
  uint32_t begin = AnyNumber32();
  Assume(begin < kManyBlocks);
  // As ProveEnds has them: that of `index` alone is looked at.
  uint32_t end = AnyNumber32();
  auto block = begin + static_cast<uint32_t>(index);
  Assume(end == 0 || IsIn(end, block + 1, kBlocks - index));
  std::array<uint32_t, kBlocks> ends = {};
  ends[index] = end;
  std::array<uint32_t, kBlocks> sums = {};
  uint32_t sum = 0;
  for (size_t i = 0; i < kBlocks; ++i) {
    // A block has fewer. More of them show what many blocks have.
    sum += AnyNumber32() & 1023;
    sums[i] = sum;
  }
  uint32_t most = AnyNumber32();
  Assume(most > 0);
  std::optional<uint32_t> length =
      JpegRunLengthAt(begin, most, ends, sums, index);

  // Block after block, as the library does.
  uint32_t before = index == 0 ? 0 : sums[index - 1];
  uint32_t counted = 0;
  for (size_t i = kBlocks; i-- > index;) {
    uint32_t with = static_cast<uint32_t>(i - index) + 1;
    bool is_end = (with == most) | (sums[i] - before > kManyJpegRunBits) |
                  (block + with == end);
    counted = is_end ? with : counted;
  }
  Check(length != 0U, "no-blocks");
  Check(length.value_or(0) == counted, "length");
}

}  // namespace
}  // namespace refold

// Each case ends the run, so that crux follows as many paths as there are cases
// and not every way through all of them.
int main() {
  for (uint32_t restart_interval : {0U, 2U, 3U}) {
    if (!refold::AnyBool()) continue;
    refold::ProveEnds(restart_interval);
    return 0;
  }
  for (size_t index = 0; index < refold::kBlocks; ++index) {
    if (!refold::AnyBool()) continue;
    refold::ProveLength(index);
    return 0;
  }
  refold::Reached();
  return 0;
}
