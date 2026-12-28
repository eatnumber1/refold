// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_part_reader.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_bits_in.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_part_scan.h"
#include "refold/jpeg_part_step.h"
#include "refold/lossless_jpeg_step.h"

namespace refold {
namespace {

// How many zeros before a number, if none follows, mean 16 zeros. Fewer mean
// the end of a run of blocks.
constexpr uint32_t kManyZeros = 15;

class PartReader {
 public:
  PartReader(const JpegPartScan &scan, bool is_progressive, const Bytes &file,
             uint64_t offset)
      : scan_(scan), is_progressive_(is_progressive), in_(file, offset) {}

  absl::StatusOr<bool> Restart() {
    firsts_ = {};
    // The run ended before.
    if (run_ != 0) return false;
    return in_.Restart();
  }

  absl::StatusOr<bool> Block(uint32_t number, size_t component,
                             JpegBlock &block) {
    const JpegPartScan::Component &of_one = scan_.components[component];
    bool is_known = true;
    if (scan_.first == 0) {
      ASSIGN_OR_RETURN(is_known, First(of_one, block[0]));
    }
    if (is_known && scan_.last > 0) {
      ASSIGN_OR_RETURN(is_known, scan_.high == 0
                                     ? Others(number, of_one.other_code, block)
                                     : Finer(number, of_one.other_code, block));
    }
    // Not from bits that are made up.
    return is_known && !in_.is_made_up();
  }

  absl::StatusOr<std::optional<JpegPartRead>> Finish() {
    ASSIGN_OR_RETURN(std::optional<uint64_t> end, in_.End());
    if (!end.has_value() || run_ != 0) return std::nullopt;
    return JpegPartRead{.end = *end,
                        .fills_with_ones = in_.fills_with_ones().value_or(true),
                        .runs = std::move(runs_)};
  }

 private:
  // nullopt if there is none.
  absl::StatusOr<std::optional<uint8_t>> Symbol(const JpegHuffmanCode &code) {
    ASSIGN_OR_RETURN(uint32_t next, in_.Next16());
    JpegHuffmanCode::Found found = code.Find(next);
    if (found.bits == 0) return std::nullopt;
    in_.Skip(found.bits);
    return found.symbol;
  }

  absl::StatusOr<bool> First(const JpegPartScan::Component &component,
                             int16_t &number) {
    if (scan_.high != 0) {
      ASSIGN_OR_RETURN(uint32_t bit, in_.Take(1));
      return RefineJpegFirst(bit, scan_.low, number);
    }
    ASSIGN_OR_RETURN(std::optional<uint8_t> bits, Symbol(component.first_code));
    if (!bits.has_value()) return false;
    JpegDistance distance = {.bits = *bits, .value = 0};
    ASSIGN_OR_RETURN(distance.value, in_.Take(distance.bits));
    int16_t &first = firsts_.at(component.index);
    first = static_cast<int16_t>(
        JpegSampleAt(distance, static_cast<uint16_t>(first)));
    return SetJpegNumber(first, scan_.low, number);
  }

  // Of a run that begins with this block.
  absl::StatusOr<bool> BeginRun(uint32_t number, uint32_t bits) {
    // Others have only the end of a block.
    if (!is_progressive_ && bits != 0) return false;
    JpegRunLength run = {.bits = bits};
    ASSIGN_OR_RETURN(run.more, in_.Take(bits));
    run_ = run.length();
    if (is_progressive_) runs_.push_back({.block = number, .length = run_});
    return true;
  }

  absl::StatusOr<bool> Others(uint32_t number, const JpegHuffmanCode &code,
                              JpegBlock &block) {
    for (uint32_t z = std::max(scan_.first, 1U); run_ == 0 && z <= scan_.last;
         ++z) {
      ASSIGN_OR_RETURN(std::optional<uint8_t> symbol, Symbol(code));
      if (!symbol.has_value()) return false;
      uint32_t zeros = *symbol >> 4;
      JpegDistance distance = {.bits = *symbol & 0xFU, .value = 0};
      if (distance.bits == 0 && zeros != kManyZeros) {
        ASSIGN_OR_RETURN(bool is_run, BeginRun(number, zeros));
        if (!is_run) return false;
        break;
      }
      z += zeros;
      if (z > scan_.last) return false;
      if (distance.bits == 0) continue;
      ASSIGN_OR_RETURN(distance.value, in_.Take(distance.bits));
      if (!SetJpegNumber(static_cast<int16_t>(JpegSampleAt(distance, 0)),
                         scan_.low, block.at(kJpegZigzag.at(z)))) {
        return false;
      }
    }
    if (run_ != 0) --run_;
    return true;
  }

  // Reads the next bit of a number that is not 0. False if it is too large
  // then.
  absl::StatusOr<bool> Refine(int16_t &value) {
    ASSIGN_OR_RETURN(uint32_t bit, in_.Take(1));
    return RefineJpegOther(bit, scan_.low, value);
  }

  absl::StatusOr<bool> Finer(uint32_t number, const JpegHuffmanCode &code,
                             JpegBlock &block) {
    uint32_t z = scan_.first;
    while (run_ == 0 && z <= scan_.last) {
      ASSIGN_OR_RETURN(std::optional<uint8_t> symbol, Symbol(code));
      if (!symbol.has_value()) return false;
      uint32_t zeros = *symbol >> 4;
      uint32_t bits = *symbol & 0xFU;
      if (bits > 1) return false;
      if (bits == 0 && zeros != kManyZeros) {
        ASSIGN_OR_RETURN(bool is_run, BeginRun(number, zeros));
        if (!is_run) return false;
        break;
      }
      uint32_t is_more = 0;
      if (bits == 1) {
        ASSIGN_OR_RETURN(is_more, in_.Take(1));
      }
      // Up to the 0 behind so many others.
      for (; z <= scan_.last; ++z) {
        int16_t &value = block.at(kJpegZigzag.at(z));
        if (value != 0) {
          ASSIGN_OR_RETURN(bool is_known, Refine(value));
          if (!is_known) return false;
        } else if (zeros-- == 0) {
          break;
        }
      }
      if (z > scan_.last) return false;
      if (bits == 1 && !SetJpegNumber(is_more == 1 ? 1 : -1, scan_.low,
                                      block.at(kJpegZigzag.at(z)))) {
        return false;
      }
      ++z;
    }
    if (run_ == 0) return true;
    for (; z <= scan_.last; ++z) {
      int16_t &value = block.at(kJpegZigzag.at(z));
      if (value == 0) continue;
      ASSIGN_OR_RETURN(bool is_known, Refine(value));
      if (!is_known) return false;
    }
    --run_;
    return true;
  }

  const JpegPartScan &scan_;
  const bool is_progressive_;
  JpegBitsIn in_;
  std::array<int16_t, kMostJpegComponents> firsts_ = {};
  // How many more blocks the last run has.
  uint32_t run_ = 0;
  std::vector<JpegRun> runs_;
};

}  // namespace

absl::StatusOr<std::optional<JpegPartRead>> ReadJpegPart(
    const JpegPartScan &scan, const JpegLayout &layout, bool is_progressive,
    const Bytes &file, uint64_t offset, std::vector<JpegMcuRow> &rows) {
  PartReader reader(scan, is_progressive, file, offset);
  absl::Status status = absl::OkStatus();
  uint32_t last_mcu = 0;
  bool is_read =
      ForEachJpegBlock(scan, layout, 0, rows,
                       [&](uint32_t mcu, size_t component, JpegBlock &block) {
                         absl::StatusOr<bool> goes_on = true;
                         if (scan.restart_interval != 0 && mcu != last_mcu &&
                             mcu % scan.restart_interval == 0) {
                           goes_on = reader.Restart();
                         }
                         last_mcu = mcu;
                         if (goes_on.ok() && *goes_on) {
                           goes_on = reader.Block(mcu, component, block);
                         }
                         status = goes_on.status();
                         return goes_on.ok() && *goes_on;
                       });
  RETURN_IF_ERROR(status);
  if (!is_read) return std::nullopt;
  return reader.Finish();
}

}  // namespace refold
