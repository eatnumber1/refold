// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What later blocks need to know of those of an H.265 picture that were
// already coded (ITU-T H.265, 6.4 and 6.5).
#ifndef REFOLD_H265_PICTURE_H_
#define REFOLD_H265_PICTURE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "refold/h265_headers.h"

namespace refold {

enum class H265Kind : uint8_t {
  // Not coded yet.
  kNone,
  kMotion,
  // All of it follows from other blocks.
  kSkipped,
  kIntra,
};

// Of 4x4 samples of luma.
struct H265Cell {
  // For both lists, x and y as they are coded.
  std::array<std::array<int16_t, 2>, 2> motion = {};
  // For both lists: -1 for none, and also for one that follows from other
  // blocks.
  std::array<int8_t, 2> references = {-1, -1};
  H265Kind kind = H265Kind::kNone;
  // Of the coding block that it is in: how often it was split, the logarithm of
  // how wide it is, and how it is divided.
  uint8_t depth = 0;
  uint8_t coding = 0;
  uint8_t shape = 0;
  bool is_lossless = false;
  int8_t quantizer = 0;
  // The mode of its luma, if it is of kIntra.
  uint8_t mode = kDc;
  // Which of the candidates its motion is from, or kNoCandidate.
  uint8_t candidate = kNoCandidate;
  // The logarithm of how wide its transform is.
  uint8_t transform = 0;
  // Which of luma and the two chroma planes have coefficients: a bit for each.
  uint8_t has = 0;
  // How many its luma block has, or 255 if they are more.
  uint8_t count = 0;

  static constexpr uint8_t kDc = 1;
  static constexpr uint8_t kNoCandidate = 9;

  bool is_intra() const { return kind == H265Kind::kIntra; }
};

// The blocks of the size H265Sequence::tree are called trees here, and stand in
// a picture from left to right and from top to bottom.
class H265Picture {
 public:
  // Whether `slice` goes on with this picture. A slice that does not depend on
  // the one before it can also begin another.
  bool GoesOnWith(const H265ParameterSets::Slice &slice) const;
  // Whether `slice`, which depends on the one before it, comes right behind
  // the last.
  bool IsNext(const H265ParameterSets::Slice &slice) const;
  // Forgets all that is here. False if the slice's parameters do not fit
  // together: then no walk over it can be done.
  bool Begin(const H265ParameterSets::Slice &slice);
  // How long the walks took since this was asked last: as many cells of blocks
  // that are skipped take about as long.
  uint64_t TakeWork() { return std::exchange(work_, 0); }
  // No slice goes on after one that could not be read.
  void Break() { next_ = kBroken; }

  // The logarithm of how wide a tree is, and how many trees there are.
  uint32_t tree() const { return tree_; }
  uint32_t columns() const { return columns_; }
  uint32_t trees() const { return columns_ * rows_; }
  uint32_t cell_columns() const { return cell_columns_; }
  uint32_t cell_rows() const { return cell_rows_; }
  int32_t order() const { return order_; }

  // Trees are coded tile by tile. These are the place of a tree in this order,
  // and the other way.
  uint32_t PlaceOf(uint32_t tree) const { return places_[tree]; }
  uint32_t TreeAt(uint32_t place) const { return trees_[place]; }
  uint32_t TileOf(uint32_t tree) const { return tiles_[tree]; }

  // Before the first element of a tree of the slice that begins with
  // `slice_address`.
  void Enter(uint32_t tree, uint32_t slice_address);
  // The slice that a tree was entered with, or kNoSlice.
  static constexpr uint32_t kNoSlice = UINT32_MAX;
  uint32_t SliceOf(uint32_t tree) const { return slices_[tree]; }

  uint32_t TreeOf(uint32_t x, uint32_t y) const {
    return (y >> tree_) * columns_ + (x >> tree_);
  }
  size_t CellAt(uint32_t x, uint32_t y) const {
    return size_t{y >> 2} * cell_columns_ + (x >> 2);
  }
  // Of a tree that was entered.
  const H265Cell &At(uint32_t x, uint32_t y) const {
    return cells_[CellAt(x, y)];
  }
  // nullptr if it was not coded yet, or is outside of the picture. One less
  // than 0 is outside.
  const H265Cell *Find(uint32_t x, uint32_t y) const {
    if (x >> 2 >= cell_columns_ || y >> 2 >= cell_rows_ ||
        slices_[TreeOf(x, y)] == kNoSlice) {
      return nullptr;
    }
    const H265Cell &cell = At(x, y);
    return cell.kind == H265Kind::kNone ? nullptr : &cell;
  }
  // Calls `change` with each cell of a block that is in the picture.
  template <class Change>
  void Fill(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
            Change change) {
    uint32_t first = x >> 2;
    uint32_t end = std::min((x + width + 3) >> 2, cell_columns_);
    uint32_t end_row = std::min((y + height + 3) >> 2, cell_rows_);
    if (first >= end) return;
    for (uint32_t row = y >> 2; row < end_row; ++row) {
      for (H265Cell &cell : std::span(cells_).subspan(
               size_t{row} * cell_columns_ + first, end - first)) {
        change(cell);
      }
    }
  }

  // The kinds of offsets (sao_type_idx) of a tree: of luma and the two chroma
  // planes; and the last class of edges that it said.
  using Offsets = std::array<uint8_t, 4>;
  Offsets &OffsetsOf(uint32_t tree) { return offsets_[tree]; }
  const Offsets &OffsetsOf(uint32_t tree) const { return offsets_[tree]; }

  // The place after the last tree of the last slice.
  void set_next(uint32_t place) { next_ = place; }
  // The quantizer of the last coding block.
  int32_t last_quantizer = 0;

 private:
  static constexpr uint32_t kBroken = UINT32_MAX;

  void MakeTiles();
  bool HasShapeOf(const H265ParameterSets::Slice &slice) const;

  uint32_t tree_ = 0;
  uint32_t columns_ = 0;
  uint32_t rows_ = 0;
  uint32_t cell_columns_ = 0;
  uint32_t cell_rows_ = 0;
  uint32_t picture_set_ = 0;
  int32_t order_ = 0;
  uint32_t next_ = kBroken;
  uint64_t work_ = 0;
  // Where the tiles begin, and the ends, in trees.
  std::vector<uint32_t> tile_columns_;
  std::vector<uint32_t> tile_rows_;
  std::vector<uint32_t> places_;
  std::vector<uint32_t> trees_;
  std::vector<uint32_t> tiles_;
  std::vector<uint32_t> slices_;
  std::vector<Offsets> offsets_;
  // Those of a tree that was not entered are left from another picture: to
  // clear them all would take long if a few bytes said that the picture is
  // large.
  std::vector<H265Cell> cells_;
};

}  // namespace refold

#endif  // REFOLD_H265_PICTURE_H_
