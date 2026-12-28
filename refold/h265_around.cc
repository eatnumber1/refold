// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_around.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>

#include "refold/h265_headers.h"
#include "refold/h265_picture.h"

namespace refold {
namespace {

// How many pictures are remembered, and how many cells they have at most. The
// last picture is, if it is as large.
constexpr size_t kMostBefore = 6;
constexpr size_t kMostCells = 3'500'000;

}  // namespace

std::optional<bool> H265Pictures::Begin(const H265ParameterSets::Slice &slice) {
  if (slice.header.is_dependent) {
    if (!last_.IsNext(slice)) return std::nullopt;
    return false;
  }
  bool begins = !last_.GoesOnWith(slice);
  if (begins) {
    size_t cells = size_t{last_.cell_columns()} * last_.cell_rows();
    if (cells != 0) before_.push_back(std::move(last_));
    last_ = {};
    size_t most =
        cells == 0 ? 0 : std::clamp<size_t>(kMostCells / cells, 1, kMostBefore);
    while (before_.size() > most) {
      // Its memory is used again.
      last_ = std::move(before_.front());
      before_.pop_front();
    }
    if (!last_.Begin(slice)) return std::nullopt;
  }
  closest_ = nullptr;
  int64_t least = INT64_MAX;
  for (const H265Picture &other : before_) {
    int64_t distance = std::abs(int64_t{other.order()} - last_.order());
    if (distance > least || other.cell_columns() != last_.cell_columns() ||
        other.cell_rows() != last_.cell_rows() ||
        other.tree() != last_.tree()) {
      continue;
    }
    least = distance;
    closest_ = &other;
  }
  return begins;
}

uint32_t H265Pictures::OffsetsNear(uint32_t tree, uint32_t plane) const {
  uint32_t columns = last_.columns();
  uint32_t left = 9;
  uint32_t above = 9;
  if (tree % columns != 0) left = last_.OffsetsOf(tree - 1)[plane];
  if (tree >= columns) above = last_.OffsetsOf(tree - columns)[plane];
  return left * 10 + above;
}

}  // namespace refold
