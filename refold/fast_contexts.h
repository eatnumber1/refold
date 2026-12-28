// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Numbers and bits of many kinds, each foreseen from three contexts
// (refold/fast_coder.h): for elements that are too rare to have tables of their
// own.
//
// As FastCoder it is one class both ways. Stored data depends on every number
// in here.
#ifndef REFOLD_FAST_CONTEXTS_H_
#define REFOLD_FAST_CONTEXTS_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "refold/fast_coder.h"
#include "refold/fast_step.h"

namespace refold {

template <class Coder>
class FastContexts {
 public:
  // Any numbers. What they are of, and which of the three each is, makes no
  // two of them the same.
  using Contexts = std::array<uint32_t, 3>;
  static constexpr uint32_t kSets = 16;

  // `coder` must outlive this. Kinds of bits are below `kinds`, and each has
  // kSets sets of weights.
  FastContexts(Coder &coder, uint32_t kinds)
      : coder_(coder),
        cells_(size_t{kRows} * kRow),
        weights_(size_t{kinds} * kSets) {}

  bool Bit(bool value, uint32_t kind, uint32_t set, const Contexts &contexts) {
    Cells cells;
    for (uint32_t i = 0; i < cells.size(); ++i) {
      cells[i] = HashOf(kind, i, contexts[i]) >> kCellShift;
    }
    return BitIn(cells, 0, value, WeightsOf(kind, set));
  }

  // A number of at most `most`, in unary.
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 const Contexts &contexts) {
    Cells row = RowsOf(kind, contexts);
    FastWeights &weights = WeightsOf(kind, set);
    for (uint32_t i = 0; i < most; ++i) {
      if (!BitIn(row, std::min(i, kRow - 1), value > i, weights)) return i;
    }
    return most;
  }

  // One of `bits` bits, below 32, the highest first.
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                const Contexts &contexts) {
    FastWeights &weights = WeightsOf(kind, set);
    Cells row = RowsOf(kind, contexts);
    // The bits so far behind a 1: all, and those that are in this row.
    uint32_t node = 1;
    uint32_t cell = 1;
    for (uint32_t i = 0; i < bits; ++i) {
      if (cell >= kRow) {
        Contexts further = contexts;
        for (uint32_t &context : further) context += node * 0x9E37'79B1U;
        row = RowsOf(kind, further);
        cell = 1;
      }
      bool bit = (value >> (bits - 1 - i) & 1) != 0;
      bit = BitIn(row, cell, bit, weights);
      node = node * 2 + (bit ? 1 : 0);
      cell = cell * 2 + (bit ? 1 : 0);
    }
    return node - (1U << bits);
  }

 private:
  static constexpr uint32_t kRows = 4'096;
  static constexpr uint32_t kRow = 16;
  static constexpr int kCellShift = std::countl_zero(kRows * kRow - 1);
  // The numbers of three cells, or of the first ones of three rows.
  using Cells = std::array<uint32_t, 3>;

  // Those of different contexts may be the same: that only costs space.
  static uint32_t HashOf(uint32_t kind, uint32_t which, uint32_t context) {
    uint32_t hash =
        context * 0x9E37'79B1U ^ (kind * 4 + which) * 0xC2B2'AE35U;
    hash ^= hash >> 15;
    return hash * 0x85EB'CA6BU;
  }
  Cells RowsOf(uint32_t kind, const Contexts &contexts) {
    Cells rows;
    for (uint32_t i = 0; i < rows.size(); ++i) {
      rows[i] = HashOf(kind, i, contexts[i]) >> kCellShift & ~(kRow - 1);
    }
    return rows;
  }
  FastWeights &WeightsOf(uint32_t kind, uint32_t set) {
    return weights_[size_t{kind} * kSets + set % kSets];
  }
  bool BitIn(const Cells &cells, uint32_t cell, bool value,
             FastWeights &weights) {
    return coder_.Bit(
        value,
        {&cells_[cells[0] + cell], &cells_[cells[1] + cell],
         &cells_[cells[2] + cell]},
        weights);
  }

  Coder &coder_;
  std::vector<FastCell> cells_;
  std::vector<FastWeights> weights_;
};

template <class Coder>
FastContexts(Coder &, uint32_t) -> FastContexts<Coder>;

}  // namespace refold

#endif  // REFOLD_FAST_CONTEXTS_H_
