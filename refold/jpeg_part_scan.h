// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the scans of a JPEG picture that has several (ITU-T T.81, annex G),
// from the numbers of all of its blocks. Progressive pictures, as many on the
// web are, send a coarse picture first and make it finer with each scan. Others
// have a scan for each component.
//
// Blocks that have nothing more in a scan are written as a run of them, and
// it is for the encoder where it ends one. Nearly all do as the library of the
// Independent JPEG Group does, and only what differs is stored.
#ifndef REFOLD_JPEG_PART_SCAN_H_
#define REFOLD_JPEG_PART_SCAN_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_numbers_out.h"
#include "refold/jpeg_part_step.h"

namespace refold {

// The end of the block with this number in the scan, and so many blocks with
// it.
struct JpegRun {
  uint32_t block = 0;
  uint32_t length = 0;
};

// How the runs that begin in some rows are chosen.
struct JpegRuns {
  // No run has more.
  uint32_t most = kMostJpegRun;
  // How long the one is that goes on behind the rows.
  uint32_t last = 0;
  // Those that end elsewhere than the library would end them, in order.
  std::vector<JpegRun> others;
};

// Some rows of MCUs of the picture, as a scan has them.
struct JpegPartRows {
  uint32_t first_row = 0;
  std::span<const JpegMcuRow> rows;
};

// Where the coding is between two rows.
struct JpegPartState {
  JpegScanState numbers;
  // How many more blocks the last run has.
  uint32_t run = 0;
};

// The numbers of the first block of the scan in the rows, and of the one behind
// them.
struct JpegBlockRange {
  uint32_t begin = 0;
  uint32_t end = 0;
};
JpegBlockRange BlocksOfRows(const JpegPartScan &scan, const JpegLayout &layout,
                            uint32_t first_row, uint32_t rows);

// How long the runs are that the library writes. With the same arguments as
// WriteJpegPart, but for `runs.last` and `runs.others`.
class JpegRunRule {
 public:
  JpegRunRule(const JpegPartScan &scan, const JpegLayout &layout,
              const JpegPartRows &part, uint32_t most);

  // Of one that begins at the end of this block, which is in the rows. nullopt
  // if it goes on behind them. It takes the same time for any.
  std::optional<uint32_t> LengthAt(uint32_t block) const;

 private:
  JpegBlockRange range_;
  uint32_t most_ = 0;
  // Of each block, behind which one a run ends at the latest, for another
  // reason than its size. 0 if that is not in the rows.
  std::vector<uint32_t> ends_;
  // How many bits follow the ends of the blocks up to each.
  std::vector<uint32_t> bits_;
};

// Appends the bytes of the rows to `out`, and moves `state` on. The last row of
// the picture ends with the last byte of the scan. False if a number has no
// code, or the rows, `runs` or `state` are none that there can be. Then `out`
// and `state` may be anything.
bool WriteJpegPart(const JpegPartScan &scan, const JpegLayout &layout,
                   const JpegPartRows &part, const JpegRuns &runs,
                   JpegPartState &state, std::vector<uint8_t> &out);

// Calls `use` with the number of each MCU that the scan has in the rows, the
// place of a component in `scan.components`, and the block that is next in the
// scan. Ends early, and is false, when `use` is.
template <class Rows, class Use>
bool ForEachJpegBlock(const JpegPartScan &scan, const JpegLayout &layout,
                      uint32_t first_row, Rows &rows, Use use) {
  auto count = static_cast<uint32_t>(rows.size());
  if (scan.components.size() == 1) {
    // Each block is an MCU.
    const JpegPartScan::Component &component = scan.components[0];
    uint32_t down = layout.components[component.index].down;
    JpegBlockRange range = BlocksOfRows(scan, layout, first_row, count);
    for (uint32_t block = range.begin; block < range.end; ++block) {
      uint32_t row = block / component.blocks_across;
      if (!use(block, size_t{0},
               rows[row / down - first_row].At(layout, component.index,
                                               block % component.blocks_across,
                                               row % down))) {
        return false;
      }
    }
    return true;
  }
  for (uint32_t row = 0; row < count; ++row) {
    for (uint32_t x = 0; x < layout.mcus_across; ++x) {
      uint32_t mcu = (first_row + row) * layout.mcus_across + x;
      for (size_t i = 0; i < scan.components.size(); ++i) {
        size_t index = scan.components[i].index;
        const JpegComponent &component = layout.components[index];
        for (uint32_t down = 0; down < component.down; ++down) {
          for (uint32_t across = 0; across < component.across; ++across) {
            if (!use(mcu, i,
                     rows[row].At(layout, index, x * component.across + across,
                                  down))) {
              return false;
            }
          }
        }
      }
    }
  }
  return true;
}

}  // namespace refold

#endif  // REFOLD_JPEG_PART_SCAN_H_
