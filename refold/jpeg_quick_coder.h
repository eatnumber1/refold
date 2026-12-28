// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes the bits of refold/jpeg_quick_model.h, each in as little as its chance
// allows. The chance is mixed from what came before in the same contexts, with
// the eight lanes of one vector for each step. Everything is done in integers,
// so it is the same on every machine. Stored data depends on every number in
// here.
#ifndef REFOLD_JPEG_QUICK_CODER_H_
#define REFOLD_JPEG_QUICK_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"

namespace refold {

// One class writes and reads: when it reads, Bit() and Digit() return the bit
// that was written, if all else that they are given is the same.
class JpegQuickCoder {
 public:
  static constexpr size_t kContexts = 6;
  // What a bit may say. A row has a cell for each.
  static constexpr uint32_t kNodes = 32;
  static constexpr uint32_t kFewestTableBits = 10;
  static constexpr uint32_t kMostTableBits = 14;

  // One that writes. It has 2^table_bits rows of 128 bytes, from
  // kFewestTableBits to kMostTableBits. The reader needs the same number.
  explicit JpegQuickCoder(uint32_t table_bits);
  // One that reads what such a one wrote. Past the end it reads zeros, so
  // anything can be read, damaged or not.
  JpegQuickCoder(uint32_t table_bits, std::span<const uint8_t> bytes);

  bool reads() const { return coder_.reads(); }

  // Where the memory of each context is.
  using Contexts = std::array<uint32_t, kContexts>;
  struct Rows {
    std::array<uint32_t, kContexts> starts = {};
  };
  Rows RowsOf(const Contexts &contexts) const;
  // Those of the same contexts for something else, `part`.
  Rows PartOf(const Rows &rows, uint32_t part) const;

  // Which weights and which correction a bit has, besides its node.
  static constexpr uint32_t kSets = 32;
  static constexpr uint32_t kCorrections = 64;
  struct Sets {
    // Each less than kSets.
    std::array<uint32_t, 2> weights = {};
    // Less than kCorrections.
    uint32_t correction = 0;
  };
  bool Bit(bool bit, uint32_t node, const Rows &rows, const Sets &sets);

  // One that hardly anything is known of: only what came before in one context,
  // less than kDigits.
  static constexpr uint32_t kDigits = 1 << 14;
  bool Digit(bool bit, uint32_t context);

  // What was written, at the end.
  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  // How likely a 1 is in a context, of 65,536, and how far it goes to the next
  // bit.
  struct Cell {
    uint16_t chance = 0x8000;
    uint16_t rate = 32'700;
  };
  static_assert(sizeof(Cell) == 4);
  static constexpr size_t kLanes = 8;
  static_assert(kContexts < kLanes);
  // The last lane is an opinion that never changes.
  using Weights = std::array<int16_t, kLanes>;
  // What the chance was where it was said to be one of these.
  static constexpr size_t kSteps = 33;
  using Correction = std::array<uint16_t, kSteps>;

  BitCoder coder_;
  uint32_t table_bits_;
  std::vector<Cell> table_;
  std::array<std::vector<Weights>, 2> weights_;
  std::vector<Correction> corrections_;
  std::vector<uint16_t> digits_;
};

}  // namespace refold

#endif  // REFOLD_JPEG_QUICK_CODER_H_
