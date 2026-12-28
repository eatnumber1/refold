// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_picture.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "refold/h265_headers.h"

namespace refold {
namespace {

// Where each of `count` parts of `size` begins, and the end (6.5.1). Empty if
// the parts do not fit.
std::vector<uint32_t> Borders(uint32_t size, uint32_t count,
                              const std::vector<uint32_t> &sizes,
                              bool are_equal) {
  std::vector<uint32_t> borders = {0};
  for (uint32_t i = 1; i < count; ++i) {
    borders.push_back(are_equal ? i * size / count
                                : borders.back() + sizes[i - 1]);
  }
  borders.push_back(size);
  for (uint32_t i = 0; i < count; ++i) {
    if (borders[i] >= borders[i + 1]) return {};
  }
  return borders;
}

std::vector<uint32_t> TileColumns(const H265ParameterSets::Slice &slice) {
  const H265Parameters &parameters = slice.parameters;
  return Borders(slice.sequence.tree_columns(), parameters.tile_columns,
                 parameters.column_widths, parameters.has_equal_tiles);
}

std::vector<uint32_t> TileRows(const H265ParameterSets::Slice &slice) {
  const H265Parameters &parameters = slice.parameters;
  return Borders(slice.sequence.tree_rows(), parameters.tile_rows,
                 parameters.row_heights, parameters.has_equal_tiles);
}

}  // namespace

bool H265Picture::HasShapeOf(const H265ParameterSets::Slice &slice) const {
  const H265Sequence &sequence = slice.sequence;
  return tree_ == sequence.tree && columns_ == sequence.tree_columns() &&
         rows_ == sequence.tree_rows() &&
         cell_columns_ == (sequence.width + 3) / 4 &&
         cell_rows_ == (sequence.height + 3) / 4 &&
         tile_columns_ == TileColumns(slice) && tile_rows_ == TileRows(slice);
}

bool H265Picture::GoesOnWith(const H265ParameterSets::Slice &slice) const {
  const H265SliceHeader &header = slice.header;
  return !header.is_first && next_ != kBroken && HasShapeOf(slice) &&
         header.picture_set == picture_set_ && header.order == order_ &&
         places_[header.address] >= next_;
}

bool H265Picture::IsNext(const H265ParameterSets::Slice &slice) const {
  return GoesOnWith(slice) && places_[slice.header.address] == next_;
}

void H265Picture::MakeTiles() {
  const std::vector<uint32_t> &columns = tile_columns_;
  const std::vector<uint32_t> &rows = tile_rows_;
  places_.assign(trees(), 0);
  trees_.assign(trees(), 0);
  tiles_.assign(trees(), 0);
  uint32_t place = 0;
  uint32_t tile = 0;
  for (size_t i = 0; i + 1 < rows.size(); ++i) {
    for (size_t j = 0; j + 1 < columns.size(); ++j, ++tile) {
      for (uint32_t row = rows[i]; row < rows[i + 1]; ++row) {
        for (uint32_t column = columns[j]; column < columns[j + 1]; ++column) {
          uint32_t tree = row * columns_ + column;
          places_[tree] = place;
          trees_[place] = tree;
          tiles_[tree] = tile;
          ++place;
        }
      }
    }
  }
}

bool H265Picture::Begin(const H265ParameterSets::Slice &slice) {
  const H265Sequence &sequence = slice.sequence;
  tree_ = sequence.tree;
  columns_ = sequence.tree_columns();
  rows_ = sequence.tree_rows();
  cell_columns_ = (sequence.width + 3) / 4;
  cell_rows_ = (sequence.height + 3) / 4;
  picture_set_ = slice.header.picture_set;
  order_ = slice.header.order;
  next_ = kBroken;
  tile_columns_ = TileColumns(slice);
  tile_rows_ = TileRows(slice);
  if (tile_columns_.empty() || tile_rows_.empty()) return false;
  MakeTiles();
  slices_.assign(trees(), kNoSlice);
  offsets_.assign(trees(), {});
  size_t cells = size_t{cell_columns_} * cell_rows_;
  if (cells_.size() < cells) cells_.resize(cells);
  // To make room takes less than to walk. More would have what is stored
  // refused (H265PackWriter::kMostCells).
  work_ += cells / 8;
  next_ = 0;
  return true;
}

void H265Picture::Enter(uint32_t tree, uint32_t slice_address) {
  slices_[tree] = slice_address;
  offsets_[tree] = {};
  uint32_t size = 1U << tree_;
  work_ += uint64_t{size / 4} * (size / 4);
  Fill(tree % columns_ << tree_, tree / columns_ << tree_, size, size,
       [](H265Cell &cell) { cell = {}; });
}

}  // namespace refold
