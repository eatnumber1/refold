// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_history.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {
namespace {

uint8_t Short(int32_t value) {
  uint32_t size = value < 0 ? 0U - static_cast<uint32_t>(value)
                            : static_cast<uint32_t>(value);
  return static_cast<uint8_t>(std::min(size, 255U));
}

int32_t CountOf(std::span<const uint8_t> levels) {
  return static_cast<int32_t>(
      std::ranges::count_if(levels, [](uint8_t level) { return level != 0; }));
}

}  // namespace

bool H264History::Knows(const H264Sequence &sequence) {
  return size_t{sequence.width} * sequence.height *
             (sequence.has_fields ? 2 : 1) <=
         kMostMacroblocks;
}

void H264History::Begin(const H264ParameterSets::Slice &slice) {
  const H264Sequence &sequence = slice.sequence;
  size_t end =
      size_t{sequence.width} * sequence.height * (sequence.has_fields ? 2 : 1);
  ++slice_;
  if (width_ != sequence.width || end_ != end) {
    // Nothing of another size helps.
    width_ = sequence.width;
    end_ = end;
    begin_ = slice_;
    before_begin_ = slice_;
    // They only grow, and what is in them is too old to be used: a stream may
    // change its size with every slice, and clearing them would take long.
    if (picture_.size() < end) {
      picture_.resize(end);
      before_.resize(end);
    }
  } else if (slice.header.first_macroblock == 0) {
    std::swap(picture_, before_);
    before_begin_ = begin_;
    begin_ = slice_;
  }
}

void H264History::Enter(const H264Place &place, int32_t quantizer) {
  at_ = place.macroblock;
  now_ = &picture_[at_];
  *now_ = {};
  now_->slice = slice_;
  now_->quantizer = quantizer;
  left_ = place.left == nullptr ? nullptr : &picture_[at_ - 1];
  above_ = place.above == nullptr ? nullptr : &picture_[at_ - width_];
  const H264Seen &earlier = before_[at_];
  earlier_ = earlier.slice >= before_begin_ ? &earlier : nullptr;
}

const H264Seen *H264History::At(int32_t columns, int32_t rows) const {
  auto column = static_cast<int32_t>(at_ % width_) + columns;
  auto row = static_cast<int32_t>(at_ / width_) + rows;
  if (column < 0 || column >= static_cast<int32_t>(width_) || row < 0) {
    return nullptr;
  }
  const H264Seen &seen =
      picture_[static_cast<size_t>(row) * width_ + static_cast<size_t>(column)];
  return seen.slice == slice_ ? &seen : nullptr;
}

int32_t H264History::TypeOf(const H264Seen *seen) {
  return seen == nullptr ? 63 : seen->macroblock.type;
}

int32_t H264History::ModeOf(const H264Seen *seen, uint32_t column,
                            uint32_t row) const {
  if (seen == nullptr) return 20;
  // The walk's own is not here before the macroblock ends.
  int32_t type = seen == now_ ? kH264Intra : seen->macroblock.type;
  if (type < kH264Intra || type >= kH264Skipped) return 21;
  if (type != kH264Intra) return 22 + (type - kH264Intra - 1) % 4;
  return seen->modes[kH264Blocks[size_t{row} * 4 + column]] + 1;
}

// The block at a place in a macroblock. If it is divided otherwise, only the
// count is known, of about as large a part.
H264History::Neighbour H264History::LumaOf(const H264Seen *seen,
                                           uint32_t column, uint32_t row,
                                           bool is_8x8) {
  if (seen == nullptr || seen->macroblock.type == kH264Samples) return {};
  size_t block = kH264Blocks[size_t{row} * 4 + column];
  size_t quarter = block / 4 * 4;
  std::span<const uint8_t> all = seen->luma;
  bool other_is_8x8 = seen->macroblock.has_8x8;
  if (is_8x8) {
    std::span<const uint8_t> levels = all.subspan(quarter * 16, 64);
    return {.levels = other_is_8x8 ? levels : std::span<const uint8_t>(),
            .count = CountOf(levels)};
  }
  if (other_is_8x8) {
    return {.levels = {},
            .count = (CountOf(all.subspan(quarter * 16, 64)) + 3) / 4};
  }
  std::span<const uint8_t> levels = all.subspan(block * 16, 16);
  return {.levels = levels, .count = CountOf(levels)};
}

H264History::Neighbours H264History::NeighboursOf(const H264Place &place,
                                                  H264Block kind, uint32_t rows,
                                                  size_t size) {
  Neighbours result;
  uint32_t block = place.block;
  auto known = [](std::span<const uint8_t> levels) {
    return Neighbour{.levels = levels, .count = CountOf(levels)};
  };
  auto each = [&](auto of) {
    if (left_ != nullptr) result.left = of(*left_);
    if (above_ != nullptr) result.above = of(*above_);
    if (earlier_ != nullptr) result.before = of(*earlier_);
  };
  if (kind == H264Block::kLumaDc) {
    each([&](const H264Seen &seen) {
      return seen.macroblock.is_whole_intra() ? known(seen.luma_dc)
                                              : Neighbour();
    });
  } else if (kind == H264Block::kChromaDc) {
    size_t plane = place.plane - 1;
    each([&](const H264Seen &seen) {
      return known(std::span(seen.chroma_dc[plane]).first(size));
    });
    if (plane == 1) {
      result.other = known(std::span(now_->chroma_dc[0]).first(size));
    }
  } else if (kind == H264Block::kChromaAc) {
    size_t plane = place.plane - 1;
    auto of = [&](const H264Seen *seen, uint32_t at, size_t in_plane) {
      return seen == nullptr ? Neighbour()
                             : known(std::span(seen->chroma[in_plane])
                                         .subspan(size_t{at} * 16 + 1, 15));
    };
    result.left = block % 2 == 1 ? of(now_, block - 1, plane)
                                 : of(left_, block + 1, plane);
    result.above = block >= 2 ? of(now_, block - 2, plane)
                              : of(above_, rows * 2 - 2 + block, plane);
    result.before = of(earlier_, block, plane);
    if (plane == 1) result.other = of(now_, block, 0);
  } else {
    bool is_8x8 = kind == H264Block::kLuma8x8;
    uint32_t step = is_8x8 ? 2 : 1;
    uint32_t column = kH264Columns[block];
    uint32_t row = kH264Rows[block];
    // The walk's own is not in now_ before the macroblock ends.
    H264Seen *now = now_;
    now->macroblock.has_8x8 = is_8x8;
    result.left = column > 0 ? LumaOf(now, column - step, row, is_8x8)
                             : LumaOf(left_, 4 - step, row, is_8x8);
    result.above = row > 0 ? LumaOf(now, column, row - step, is_8x8)
                           : LumaOf(above_, column, 4 - step, is_8x8);
    result.before = LumaOf(earlier_, column, row, is_8x8);
    if (kind == H264Block::kLumaAc) {
      for (Neighbour *one : {&result.left, &result.above, &result.before}) {
        if (!one->levels.empty()) one->levels = one->levels.subspan(1);
      }
    }
  }
  return result;
}

void H264History::Keep(const H264Place &place, H264Block kind,
                       std::span<const int32_t> values) {
  bool is_ac = kind == H264Block::kLumaAc || kind == H264Block::kChromaAc;
  std::span<uint8_t> seen;
  if (kind == H264Block::kLumaDc) {
    seen = now_->luma_dc;
  } else if (kind == H264Block::kChromaDc) {
    seen = now_->chroma_dc[place.plane - 1];
  } else {
    seen = place.plane == 0 ? std::span<uint8_t>(now_->luma)
                            : std::span<uint8_t>(now_->chroma[place.plane - 1]);
    seen = seen.subspan(size_t{place.block} * 16 + (is_ac ? 1 : 0));
  }
  std::ranges::transform(values, seen.begin(), Short);
  if (kind == H264Block::kLumaDc) return;
  size_t first =
      kind == H264Block::kChromaDc ? 0 : size_t{place.block} * 16 + is_ac;
  for (size_t i = 0; i < values.size(); ++i) {
    if (values[i] >= 0) continue;
    if (kind == H264Block::kChromaDc) {
      now_->chroma_dc_signs[place.plane - 1].set(i);
    } else if (place.plane == 0) {
      now_->luma_signs.set(first + i);
    } else {
      now_->chroma_signs[place.plane - 1].set(first + i);
    }
  }
}

}  // namespace refold
