// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_part_scan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_numbers_out.h"
#include "refold/jpeg_part_step.h"
#include "refold/jpeg_run_ends.h"

namespace refold {
namespace {

constexpr uint32_t kManyZeros = 0xF0;

// Whether the scan has numbers of blocks other than the first, and those have
// had scans before.
bool Refines(const JpegPartScan &scan) {
  return scan.high != 0 && scan.last > 0;
}

// Writes the blocks of a scan. False if a number has no code.
class PartWriter {
 public:
  PartWriter(const JpegPartScan &scan, const JpegRunRule &rule,
             const JpegRuns &runs, JpegPartState &state,
             std::vector<uint8_t> &out)
      : scan_(scan),
        rule_(rule),
        runs_(runs),
        state_(state),
        out_(out, state.numbers) {}

  // False if a run goes on behind the marker.
  bool Restart(uint32_t number) {
    out_.Restart(number);
    return state_.run == 0;
  }

  // Of the component with this place in the scan. `number` is that of the MCU,
  // which is the block if it has one.
  bool Block(uint32_t number, size_t component, const JpegBlock &block) {
    const JpegPartScan::Component &of_one = scan_.components[component];
    if (scan_.first == 0) {
      auto first = static_cast<int16_t>(JpegFirstPart(block[0], scan_.low));
      if (scan_.high != 0) {
        out_.Bits(static_cast<uint32_t>(first) & 1, 1);
      } else if (!out_.First(of_one.first_code, of_one.index, first)) {
        return false;
      }
    }
    if (scan_.last == 0) return true;
    return Refines(scan_) ? Finer(number, of_one.other_code, block)
                          : Others(number, of_one.other_code, block);
  }

  // False if there is a run that has not begun.
  bool Finish(bool is_last) {
    out_.Finish(is_last);
    return next_run_ == runs_.others.size() && (!is_last || state_.run == 0);
  }

 private:
  // The numbers but the first, if no scan before had them.
  bool Others(uint32_t number, const JpegHuffmanCode &code,
              const JpegBlock &block) {
    uint32_t zeros = 0;
    for (uint32_t z = std::max(scan_.first, 1U); z <= scan_.last; ++z) {
      int16_t value = block.at(kJpegZigzag.at(z));
      auto size = static_cast<int16_t>(JpegOtherPart(value, scan_.low));
      if (size == 0) {
        ++zeros;
        continue;
      }
      if (state_.run != 0 ||
          !out_.Other(code, zeros,
                      value < 0 ? static_cast<int16_t>(-size) : size)) {
        return false;
      }
      zeros = 0;
    }
    return zeros == 0 || End(number, code);
  }

  // Those that a scan before had, with a bit more.
  bool Finer(uint32_t number, const JpegHuffmanCode &code,
             const JpegBlock &block) {
    // Behind the last one that is new.
    uint32_t end = scan_.last + 1;
    while (end > scan_.first &&
           JpegOtherPart(block.at(kJpegZigzag.at(end - 1)), scan_.low) != 1) {
      --end;
    }
    if (end > scan_.first && state_.run != 0) return false;
    uint32_t zeros = 0;
    // Those of a run follow the next code.
    bits_.clear();
    for (uint32_t z = scan_.first; z < end; ++z) {
      int16_t value = block.at(kJpegZigzag.at(z));
      uint32_t size = JpegOtherPart(value, scan_.low);
      if (size == 0) {
        ++zeros;
        continue;
      }
      for (; zeros >= 16; zeros -= 16) {
        if (!out_.Symbol(code, kManyZeros)) return false;
        WriteBits();
      }
      if (size != 1) {
        bits_.push_back(size & 1);
        continue;
      }
      if (!out_.Symbol(code, zeros << 4 | 1)) return false;
      out_.Bits(value < 0 ? 0 : 1, 1);
      WriteBits();
      zeros = 0;
    }
    if (end > scan_.last) return true;
    if (!End(number, code)) return false;
    for (uint32_t z = end; z <= scan_.last; ++z) {
      uint32_t size = JpegOtherPart(block.at(kJpegZigzag.at(z)), scan_.low);
      if (size != 0) bits_.push_back(size & 1);
    }
    WriteBits();
    return true;
  }

  void WriteBits() {
    for (uint32_t bit : bits_) out_.Bits(bit, 1);
    bits_.clear();
  }

  // That of a block. The run that it is in goes on, or one begins.
  bool End(uint32_t number, const JpegHuffmanCode &code) {
    if (state_.run != 0) {
      --state_.run;
      return true;
    }
    uint32_t length = 0;
    if (next_run_ < runs_.others.size() &&
        runs_.others[next_run_].block == number) {
      length = runs_.others[next_run_++].length;
    } else {
      length = rule_.LengthAt(number).value_or(runs_.last);
    }
    if (length == 0 || length > kMostJpegRun) return false;
    JpegRunLength run = JpegRunLengthOf(length);
    if (!out_.Symbol(code, run.bits << 4)) return false;
    out_.Bits(run.more, run.bits);
    state_.run = length - 1;
    return true;
  }

  const JpegPartScan &scan_;
  const JpegRunRule &rule_;
  const JpegRuns &runs_;
  JpegPartState &state_;
  JpegNumbersOut out_;
  size_t next_run_ = 0;
  std::vector<uint32_t> bits_;
};

}  // namespace

JpegBlockRange BlocksOfRows(const JpegPartScan &scan, const JpegLayout &layout,
                            uint32_t first_row, uint32_t rows) {
  if (scan.components.size() != 1) {
    return {.begin = first_row * layout.mcus_across,
            .end = (first_row + rows) * layout.mcus_across};
  }
  const JpegPartScan::Component &component = scan.components[0];
  uint32_t down = layout.components[component.index].down;
  // Of several rows of blocks in the last MCUs, not all are there.
  auto begin = [&](uint32_t row) {
    return std::min(row * down, component.blocks_down) *
           component.blocks_across;
  };
  return {.begin = begin(first_row), .end = begin(first_row + rows)};
}

JpegRunRule::JpegRunRule(const JpegPartScan &scan, const JpegLayout &layout,
                         const JpegPartRows &part, uint32_t most)
    : range_(BlocksOfRows(scan, layout, part.first_row,
                          static_cast<uint32_t>(part.rows.size()))),
      most_(most) {
  // Only scans of one component have runs.
  if (scan.first == 0) return;
  ends_.reserve(range_.end - range_.begin);
  bits_.reserve(range_.end - range_.begin);
  uint32_t all_bits = 0;
  ForEachJpegBlock(
      scan, layout, part.first_row, part.rows,
      [&](uint32_t number, size_t /*component*/, const JpegBlock &block) {
        // Whether a number is in the scan that was 0 before, and how many bits
        // follow the last of those.
        bool has_new = false;
        uint32_t bits = 0;
        for (uint32_t z = scan.first; z <= scan.last; ++z) {
          uint32_t size = JpegOtherPart(block.at(kJpegZigzag.at(z)), scan.low);
          if (size == 0) continue;
          if (scan.high == 0 || size == 1) {
            has_new = true;
            bits = 0;
          } else {
            ++bits;
          }
        }
        if (has_new && !ends_.empty()) ends_.back() = number;
        ends_.push_back(0);
        bits_.push_back(all_bits += bits);
        return true;
      });
  FindJpegRunEnds(
      {.begin = range_.begin,
       .scan_end = BlocksOfRows(scan, layout, 0, layout.mcu_rows).end,
       .restart_interval = scan.restart_interval},
      ends_);
}

std::optional<uint32_t> JpegRunRule::LengthAt(uint32_t block) const {
  if (ends_.empty()) return 1;
  return JpegRunLengthAt(range_.begin, most_, ends_, bits_,
                         block - range_.begin);
}

bool WriteJpegPart(const JpegPartScan &scan, const JpegLayout &layout,
                   const JpegPartRows &part, const JpegRuns &runs,
                   JpegPartState &state, std::vector<uint8_t> &out) {
  const JpegBitsLeft &left = state.numbers.left;
  if (part.rows.empty() || part.first_row >= layout.mcu_rows ||
      part.rows.size() > layout.mcu_rows - part.first_row || left.count >= 8 ||
      left.bits >> left.count != 0) {
    return false;
  }
  JpegRunRule rule(scan, layout, part, runs.most);
  PartWriter writer(scan, rule, runs, state, out);
  uint32_t last_mcu = 0;
  bool is_written = ForEachJpegBlock(
      scan, layout, part.first_row, part.rows,
      [&](uint32_t mcu, size_t component, const JpegBlock &block) {
        // The first block of an MCU.
        if (scan.restart_interval != 0 && mcu != 0 && mcu != last_mcu &&
            mcu % scan.restart_interval == 0 &&
            !writer.Restart(mcu / scan.restart_interval - 1)) {
          return false;
        }
        last_mcu = mcu;
        return writer.Block(mcu, component, block);
      });
  return is_written &&
         writer.Finish(part.first_row + part.rows.size() == layout.mcu_rows);
}

}  // namespace refold
