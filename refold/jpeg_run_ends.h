// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where the library of the Independent JPEG Group ends a run of blocks that
// have nothing more in a scan. refold/core/proof/jpeg_run_ends_proof.cc proves
// that this is what counting block after block finds.
#ifndef REFOLD_JPEG_RUN_ENDS_H_
#define REFOLD_JPEG_RUN_ENDS_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace refold {

// The library ends a run as soon as more bits than this follow it.
inline constexpr uint32_t kManyJpegRunBits = 937;

// The blocks of a scan that has these.
struct JpegRunBlocks {
  // The number of the first that is looked at.
  uint32_t begin = 0;
  // Behind the last of the scan.
  uint32_t scan_end = 0;
  // After how many all begins anew, or 0.
  uint32_t restart_interval = 0;
};

// Each of `ends` is not 0 if a run cannot go on behind this block, as the next
// has something new. After this it is the number of the block before which a
// run has to end that is there, or 0 if that is behind these blocks.
inline void FindJpegRunEnds(const JpegRunBlocks &blocks,
                            std::span<uint32_t> ends) {
  uint32_t end = 0;
  for (size_t i = ends.size(); i-- > 0;) {
    uint32_t next = blocks.begin + static_cast<uint32_t>(i) + 1;
    if (ends[i] != 0 || next == blocks.scan_end ||
        (blocks.restart_interval != 0 && next % blocks.restart_interval == 0)) {
      end = next;
    }
    ends[i] = end;
  }
}

// How long a run of no more than `most` blocks is that begins with the one at
// `index`. nullopt if it goes on behind the last. `bits` has how many bits
// follow the blocks up to each. It takes the same time for any.
inline std::optional<uint32_t> JpegRunLengthAt(uint32_t begin, uint32_t most,
                                               std::span<const uint32_t> ends,
                                               std::span<const uint32_t> bits,
                                               size_t index) {
  if (ends[index] != 0) {
    most = std::min(most, ends[index] - begin - static_cast<uint32_t>(index));
  }
  size_t left = bits.size() - index;
  // Up to the block with which there are too many bits.
  uint32_t before = index == 0 ? 0 : bits[index - 1];
  std::span<const uint32_t> run =
      bits.subspan(index, std::min<size_t>(most, left));
  auto many =
      std::upper_bound(run.begin(), run.end(), before + kManyJpegRunBits);
  if (many != run.end()) return static_cast<uint32_t>(many - run.begin()) + 1;
  if (most > left) return std::nullopt;
  return most;
}

}  // namespace refold

#endif  // REFOLD_JPEG_RUN_ENDS_H_
