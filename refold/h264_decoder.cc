// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "refold/h264_deblocking.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_prediction.h"
#include "refold/h264_references.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/h264_transform.h"

namespace refold {
namespace {

// When a 4x4 block is coded, by its place in rows.
constexpr std::array<uint8_t, 16> kWhen = {0, 1, 4,  5,  2,  3,  6,  7,
                                           8, 9, 12, 13, 10, 11, 14, 15};
constexpr uint32_t ColumnOf(uint32_t block) {
  return block / 4 % 2 * 2 + block % 2;
}
constexpr uint32_t RowOf(uint32_t block) {
  return block / 8 * 2 + block / 2 % 2;
}

std::unique_ptr<H264Frame> MakeFrame(const H264Sequence &sequence) {
  auto frame = std::make_unique<H264Frame>();
  size_t width = size_t{sequence.width} * 16;
  size_t height = size_t{sequence.frame_height()} * 16;
  auto fill = [](H264Plane &plane, size_t columns, size_t rows, uint32_t bits) {
    plane.width = columns;
    plane.height = rows;
    plane.samples.assign(columns * rows,
                         static_cast<uint16_t>(1U << (bits - 1)));
  };
  fill(frame->planes[0], width, height, sequence.luma_bits);
  if (sequence.chroma != 0) {
    for (size_t plane = 1; plane <= 2; ++plane) {
      fill(frame->planes[plane], width / 2,
           sequence.chroma == 1 ? height / 2 : height, sequence.chroma_bits);
    }
  }
  frame->blocks_in_row = width / 4;
  frame->motion.resize(width / 4 * (height / 4));
  return frame;
}

int32_t Median(int32_t a, int32_t b, int32_t c) {
  return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

int16_t Wrap(int32_t value) { return static_cast<int16_t>(value); }

// How far two pictures are apart (DiffPicOrderCnt), within what 8.4.1.2.3 uses.
int32_t Distance(int32_t one, int32_t other) {
  return static_cast<int32_t>(
      std::clamp<int64_t>(int64_t{one} - other, -128, 127));
}

// DistScaleFactor for a picture `now` between two others, which are not at the
// same time.
int32_t DistanceScale(int32_t now, int32_t first, int32_t second) {
  int32_t whole = Distance(second, first);
  int32_t part = Distance(now, first);
  int32_t inverse = (16384 + std::abs(whole / 2)) / whole;
  return std::clamp((part * inverse + 32) >> 6, -1024, 1023);
}

}  // namespace

bool H264Decoder::Knows(const H264ParameterSets::Slice &slice) {
  const H264Sequence &sequence = slice.sequence;
  if (!CanWalkH264Slice(slice) || sequence.chroma > 2 ||
      sequence.may_skip_transform ||
      sequence.most_references > H264References::kMost) {
    return false;
  }
  size_t size = size_t{sequence.width} * sequence.frame_height();
  size_t pictures = std::max<size_t>(sequence.most_references, 1) + 2;
  if (size * pictures > kMostMacroblocks) return false;
  if (std::ranges::any_of(
          slice.parameters.chroma_quantizers,
          [](int32_t value) { return value < -12 || value > 12; })) {
    return false;
  }
  const H264SliceHeader &header = slice.header;
  if (std::ranges::any_of(header.weight_bits,
                          [](uint32_t shift) { return shift > 7; })) {
    return false;
  }
  for (const std::vector<H264Weight> &weights : header.weights) {
    for (const H264Weight &weight : weights) {
      for (size_t plane = 0; plane < 3; ++plane) {
        if (weight.weights[plane] < -128 || weight.weights[plane] > 128 ||
            weight.offsets[plane] < -128 || weight.offsets[plane] > 127) {
          return false;
        }
      }
    }
  }
  return header.deblocking <= 2 &&
         std::ranges::all_of(header.deblocking_offsets, [](int32_t offset) {
           return offset >= -6 && offset <= 6;
         });
}

bool H264Decoder::BeginsPicture(const H264ParameterSets::Slice &slice) const {
  if (!is_open_) return true;
  const H264SliceHeader &one = first_.header;
  const H264SliceHeader &other = slice.header;
  return one.frame_number != other.frame_number ||
         one.picture_set != other.picture_set ||
         one.is_reference != other.is_reference || one.idr != other.idr ||
         one.order != other.order || one.order_deltas != other.order_deltas ||
         first_.sequence.width != slice.sequence.width ||
         first_.sequence.frame_height() != slice.sequence.frame_height() ||
         first_.sequence.chroma != slice.sequence.chroma ||
         first_.sequence.luma_bits != slice.sequence.luma_bits ||
         first_.sequence.chroma_bits != slice.sequence.chroma_bits;
}

void H264Decoder::Begin(const H264ParameterSets::Slice &slice) {
  bool is_new = BeginsPicture(slice);
  if (is_new) End();
  slice_ = slice;
  if (is_new) {
    const H264Sequence &sequence = slice.sequence;
    // Pictures of another kind cannot be predicted from.
    if (blank_ == nullptr || first_.sequence.width != sequence.width ||
        first_.sequence.frame_height() != sequence.frame_height() ||
        first_.sequence.chroma != sequence.chroma ||
        first_.sequence.luma_bits != sequence.luma_bits ||
        first_.sequence.chroma_bits != sequence.chroma_bits) {
      references_ = {};
      blank_ = MakeFrame(sequence);
    }
    first_ = slice;
    pictures_.push_back(MakeFrame(sequence));
    frame_ = pictures_.back().get();
    frame_->number = ++frames_;
    references_.Begin(slice, *frame_);
    DropPictures();
    edges_.assign(size_t{sequence.width} * sequence.frame_height(), {});
    modes_.assign(frame_->motion.size(), -1);
    slices_ = 0;
    is_open_ = true;
  }
  ++slices_;
  scales_ = MakeH264Scales(slice.sequence, slice.parameters);
  quantizer_ = slice.header.quantizer;
  now_ = nullptr;
  lists_ = references_.Lists(slice, frame_->order);
  for (std::vector<H264Reference> &list : lists_) {
    for (H264Reference &reference : list) {
      if (reference.frame == nullptr) reference.frame = blank_.get();
    }
  }
  implicit_.clear();
  if (slice.header.type != H264SliceType::kB) return;
  // 8.4.2.3.1
  for (const H264Reference &first : lists_[0]) {
    std::vector<int32_t> &weights = implicit_.emplace_back();
    for (const H264Reference &second : lists_[1]) {
      int32_t weight = 32;
      if (!first.is_long_term && !second.is_long_term &&
          first.frame->order != second.frame->order) {
        int32_t scale = DistanceScale(frame_->order, first.frame->order,
                                      second.frame->order) >>
                        2;
        if (scale >= -64 && scale <= 128) weight = scale;
      }
      weights.push_back(weight);
    }
  }
}

void H264Decoder::End() {
  if (!is_open_) return;
  is_open_ = false;
  DeblockH264(edges_, slice_.sequence.luma_bits, slice_.sequence.chroma_bits,
              *frame_);
  references_.End(first_, *frame_);
  // They may name pictures that go now.
  lists_ = {};
  DropPictures();
}

void H264Decoder::DropPictures() {
  std::vector<const H264Frame *> kept = references_.frames();
  std::erase_if(pictures_, [&](const std::unique_ptr<H264Frame> &one) {
    return one.get() != frame_ && !absl::c_linear_search(kept, one.get());
  });
}

void H264Decoder::Enter(const H264Place &place) {
  if (now_ == place.now) return;
  now_ = place.now;
  macroblock_ = place.macroblock;
  column_ = macroblock_ % slice_.sequence.width;
  row_ = macroblock_ / slice_.sequence.width;
  contents_ = {};
  is_prepared_ = false;
  luma_end_ = 0;
  has_chroma_ = false;
  chroma_end_ = {};
  has_motion_ = false;
  has_direct_ = false;
}

const H264Edges *H264Decoder::At(int32_t columns, int32_t rows) const {
  int64_t column = static_cast<int64_t>(column_) + columns;
  int64_t row = static_cast<int64_t>(row_) + rows;
  if (column < 0 || column >= slice_.sequence.width || row < 0) return nullptr;
  const H264Edges &other =
      edges_[static_cast<size_t>(row) * slice_.sequence.width +
             static_cast<size_t>(column)];
  return other.slice == slices_ ? &other : nullptr;
}

bool H264Decoder::IsUsable(int32_t columns, int32_t rows) const {
  const H264Edges *other = At(columns, rows);
  return other != nullptr &&
         (other->is_intra || !slice_.parameters.has_constrained_intra);
}

bool H264Decoder::Skipped(const H264Place &place, uint32_t, bool value) {
  Enter(place);
  return value;
}

uint8_t H264Decoder::Type(const H264Place &place, uint32_t, uint8_t value) {
  Enter(place);
  return value;
}

void H264Decoder::Samples(std::span<const uint8_t> samples) {
  contents_.samples.assign(samples.begin(), samples.end());
}

uint8_t H264Decoder::QuarterType(const H264Place &place, uint8_t value) {
  contents_.quarter_types[place.block] = value;
  return value;
}

int32_t H264Decoder::QuantizerChange(const H264Place &, bool, int32_t value) {
  int32_t least = -6 * static_cast<int32_t>(slice_.sequence.luma_bits - 8);
  int32_t count = 52 - least;
  int32_t next = (quantizer_ + value - least) % count;
  quantizer_ = (next < 0 ? next + count : next) + least;
  return value;
}

bool H264Decoder::Coefficients(const H264Place &place, H264Block kind, uint32_t,
                               uint32_t, std::span<const int32_t> values) {
  std::span<int32_t> to;
  size_t block = size_t{place.block} * 16;
  switch (kind) {
    case H264Block::kLumaDc:
      to = contents_.luma_dc;
      break;
    case H264Block::kLumaAc:
      contents_.has_luma |= 1U << place.block;
      to = std::span(contents_.luma).subspan(block + 1);
      break;
    case H264Block::kLuma4x4:
    case H264Block::kLuma8x8:
      contents_.has_luma |= 1U << place.block;
      to = std::span(contents_.luma).subspan(block);
      break;
    case H264Block::kChromaDc:
      to = contents_.chroma_dc[place.plane - 1];
      break;
    case H264Block::kChromaAc:
      to = std::span(contents_.chroma[place.plane - 1]).subspan(block + 1);
      break;
  }
  std::ranges::copy(values, to.begin());
  return true;
}

// 8.3.1.1 and 8.3.2.1
int8_t H264Decoder::ForeseeMode(const H264Place &place) const {
  uint32_t column = ColumnOf(place.block);
  uint32_t row = RowOf(place.block);
  size_t at = (row_ * 4 + row) * frame_->blocks_in_row + column_ * 4 + column;
  // -1 for one that makes the mean be foreseen.
  auto mode_of = [&](bool is_inside, int32_t columns, int32_t rows,
                     size_t block) -> int8_t {
    if (!is_inside && At(columns, rows) == nullptr) return -1;
    int8_t mode = modes_[block];
    if (mode >= 0) return mode;
    return slice_.parameters.has_constrained_intra
               ? int8_t{-1}
               : static_cast<int8_t>(H264Mode::kMean);
  };
  int8_t left = mode_of(column > 0, -1, 0, at - 1);
  int8_t above = mode_of(row > 0, 0, -1, at - frame_->blocks_in_row);
  return left < 0 || above < 0 ? static_cast<int8_t>(H264Mode::kMean)
                               : std::min(left, above);
}

int8_t H264Decoder::IntraMode(const H264Place &place, int8_t value) {
  size_t at = (row_ * 4 + RowOf(place.block)) * frame_->blocks_in_row +
              column_ * 4 + ColumnOf(place.block);
  auto foreseen = int32_t{ForeseeMode(place)};
  int32_t mode = value < 0 ? foreseen : value < foreseen ? value : value + 1;
  uint32_t size = now_->has_8x8 ? 2 : 1;
  for (uint32_t y = 0; y < size; ++y) {
    std::fill_n(
        modes_.begin() + static_cast<ptrdiff_t>(at + y * frame_->blocks_in_row),
        size, static_cast<int8_t>(mode));
  }
  return value;
}

H264Motion &H264Decoder::MotionAt(uint32_t column, uint32_t row) {
  return frame_
      ->motion[(row_ * 4 + row) * frame_->blocks_in_row + column_ * 4 + column];
}

H264Decoder::Neighbour H264Decoder::MotionOf(size_t list, int32_t column,
                                             int32_t row, uint32_t from) const {
  if (column >= 0 && column < 4 && row >= 0) {
    int32_t block = row * 4 + column;
    if (kWhen[static_cast<size_t>(block)] >= from) return {};
  } else {
    if (row >= 0 && column >= 4) return {};
    int32_t columns = column < 0 ? -1 : column >= 4 ? 1 : 0;
    if (At(columns, row < 0 ? -1 : 0) == nullptr) return {};
  }
  size_t x = column_ * 4 + static_cast<size_t>(column + 4) - 4;
  size_t y = row_ * 4 + static_cast<size_t>(row + 4) - 4;
  const H264Motion &motion = frame_->motion[y * frame_->blocks_in_row + x];
  return {.is_there = true,
          .reference = motion.references[list],
          .vector = motion.vectors[list]};
}

// To the left, above, and above to the right or else to the left (8.4.1.3.2).
std::array<H264Decoder::Neighbour, 3> H264Decoder::NeighboursOf(
    size_t list, const Part &part) const {
  auto column = static_cast<int32_t>(part.column);
  auto row = static_cast<int32_t>(part.row);
  uint32_t from = kWhen[part.row * 4 + part.column];
  Neighbour corner = MotionOf(list, column + static_cast<int32_t>(part.columns),
                              row - 1, from);
  if (!corner.is_there) corner = MotionOf(list, column - 1, row - 1, from);
  return {MotionOf(list, column - 1, row, from),
          MotionOf(list, column, row - 1, from), corner};
}

// 8.4.1.3
H264Vector H264Decoder::Foresee(size_t list, int32_t reference,
                                const Part &part) const {
  auto [left, above, corner] = NeighboursOf(list, part);
  if (part.rows == 2 && part.columns == 4) {
    const Neighbour &one = part.row == 0 ? above : left;
    if (one.reference == reference) return one.vector;
  }
  if (part.rows == 4 && part.columns == 2) {
    const Neighbour &one = part.column == 0 ? left : corner;
    if (one.reference == reference) return one.vector;
  }
  if (!above.is_there && !corner.is_there && left.is_there) return left.vector;
  int count = 0;
  H264Vector only;
  for (const Neighbour *one : {&left, &above, &corner}) {
    if (one->reference != reference) continue;
    ++count;
    only = one->vector;
  }
  if (count == 1) return only;
  return {.x = Wrap(Median(left.vector.x, above.vector.x, corner.vector.x)),
          .y = Wrap(Median(left.vector.y, above.vector.y, corner.vector.y))};
}

void H264Decoder::SetMotion(size_t list, const Part &part, int32_t reference,
                            H264Vector vector) {
  uint64_t picture = 0;
  int32_t order = 0;
  if (reference >= 0) {
    const H264Frame &frame =
        *lists_[list][static_cast<size_t>(reference)].frame;
    picture = frame.number;
    order = frame.order;
  }
  for (uint32_t y = part.row; y < part.row + part.rows; ++y) {
    for (uint32_t x = part.column; x < part.column + part.columns; ++x) {
      H264Motion &motion = MotionAt(x, y);
      motion.vectors[list] = vector;
      motion.references[list] = static_cast<int8_t>(reference);
      motion.pictures[list] = picture;
      motion.orders[list] = order;
    }
  }
}

void H264Decoder::BeginMotion() {
  if (has_motion_) return;
  has_motion_ = true;
  bool is_b = slice_.header.type == H264SliceType::kB;
  if (now_->is_intra()) {
    for (size_t list = 0; list < 2; ++list) SetMotion(list, {}, -1, {});
    return;
  }
  if (now_->type == kH264Skipped && !is_b) return MakeSkipped();
  for (uint32_t quarter = 0; quarter < 4; ++quarter) {
    // The type 22 of B is that whose quarters have types.
    if (is_b && (now_->type == kH264Skipped || now_->type == 0 ||
                 (now_->type == 22 && contents_.quarter_types[quarter] == 0))) {
      MakeDirect(quarter);
      continue;
    }
    Part part = {.column = quarter % 2 * 2,
                 .row = quarter / 2 * 2,
                 .columns = 2,
                 .rows = 2};
    for (size_t list = 0; list < 2; ++list) {
      SetMotion(list, part, now_->references[list][quarter], {});
    }
  }
}

// 8.4.1.1
void H264Decoder::MakeSkipped() {
  Neighbour left = MotionOf(0, -1, 0, 0);
  Neighbour above = MotionOf(0, 0, -1, 0);
  auto stands = [](const Neighbour &one) {
    return !one.is_there || (one.reference == 0 && one.vector == H264Vector{});
  };
  H264Vector vector;
  if (!stands(left) && !stands(above)) vector = Foresee(0, 0, {});
  SetMotion(0, {}, 0, vector);
  SetMotion(1, {}, -1, {});
}

// The pictures and vectors that all blocks of a macroblock share (8.4.1.2.2).
void H264Decoder::ForeseeDirect() {
  if (has_direct_) return;
  has_direct_ = true;
  direct_ = {};
  for (size_t list = 0; list < 2; ++list) {
    int32_t least = -1;
    for (const Neighbour &one : NeighboursOf(list, {})) {
      if (one.reference < 0) continue;
      least = least < 0 ? one.reference : std::min(least, one.reference);
    }
    direct_.references[list] = static_cast<int8_t>(least);
    if (least >= 0) direct_.vectors[list] = Foresee(list, least, {});
  }
  if (direct_.references[0] < 0 && direct_.references[1] < 0) {
    direct_.references = {0, 0};
  }
}

// `beside` is the block in the same place of the first picture of list 1, or
// nullptr if that has no motion.
H264Motion H264Decoder::SpatialDirect(const H264Motion *beside) const {
  H264Motion motion = direct_;
  bool stands = false;
  if (beside != nullptr && !lists_[1][0].is_long_term) {
    size_t list = beside->references[0] >= 0 ? 0 : 1;
    H264Vector vector = beside->vectors[list];
    stands = beside->references[list] == 0 && std::abs(vector.x) <= 1 &&
             std::abs(vector.y) <= 1;
  }
  if (!stands) return motion;
  for (size_t list = 0; list < 2; ++list) {
    if (motion.references[list] == 0) motion.vectors[list] = {};
  }
  return motion;
}

// 8.4.1.2.3
H264Motion H264Decoder::TemporalDirect(const H264Motion *beside) const {
  H264Motion motion;
  motion.references = {0, 0};
  H264Vector vector;
  if (beside != nullptr) {
    size_t list = beside->references[0] >= 0 ? 0 : 1;
    vector = beside->vectors[list];
    auto found = std::ranges::find_if(lists_[0], [&](const H264Reference &one) {
      return one.frame->number == beside->pictures[list];
    });
    if (found != lists_[0].end()) {
      motion.references[0] = static_cast<int8_t>(found - lists_[0].begin());
    }
  }
  const H264Reference &first =
      lists_[0][static_cast<size_t>(motion.references[0])];
  int32_t order = first.frame->order;
  int32_t last = lists_[1][0].frame->order;
  if (first.is_long_term || order == last) {
    motion.vectors[0] = vector;
    return motion;
  }
  int32_t scale = DistanceScale(frame_->order, order, last);
  auto part = [&](int16_t value) { return Wrap((scale * value + 128) >> 8); };
  motion.vectors[0] = {.x = part(vector.x), .y = part(vector.y)};
  motion.vectors[1] = {.x = Wrap(motion.vectors[0].x - vector.x),
                       .y = Wrap(motion.vectors[0].y - vector.y)};
  return motion;
}

void H264Decoder::MakeDirect(uint32_t quarter) {
  bool is_spatial = slice_.header.is_direct_spatial;
  if (is_spatial) ForeseeDirect();
  const H264Frame &other = *lists_[1][0].frame;
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t x = quarter % 2 * 2 + i % 2;
    uint32_t y = quarter / 2 * 2 + i / 2;
    // With direct_8x8 all four are like the one at the macroblock's corner.
    bool is_corner = slice_.sequence.direct_8x8;
    size_t column = column_ * 4 + (is_corner ? quarter % 2 * 3 : x);
    size_t row = row_ * 4 + (is_corner ? quarter / 2 * 3 : y);
    const H264Motion &there = other.motion[row * other.blocks_in_row + column];
    const H264Motion *beside =
        there.references[0] < 0 && there.references[1] < 0 ? nullptr : &there;
    H264Motion motion =
        is_spatial ? SpatialDirect(beside) : TemporalDirect(beside);
    for (size_t list = 0; list < 2; ++list) {
      SetMotion(list, {.column = x, .row = y, .columns = 1, .rows = 1},
                motion.references[list], motion.vectors[list]);
    }
  }
}

H264Vector H264Decoder::ForeseeMotion(const H264Place &place) {
  BeginMotion();
  return Foresee(
      place.list,
      now_->references[place.list][place.row / 2 * 2 + place.column / 2],
      {.column = place.column,
       .row = place.row,
       .columns = place.columns,
       .rows = place.rows});
}

void H264Decoder::ForeseeSkipped(const H264Place &place) {
  Enter(place);
  if (slice_.header.type != H264SliceType::kB) return MakeSkipped();
  for (uint32_t quarter = 0; quarter < 4; ++quarter) MakeDirect(quarter);
}

int32_t H264Decoder::Motion(const H264Place &place, uint32_t coordinate,
                            uint32_t, int32_t value) {
  if (coordinate == 0) {
    foreseen_ = ForeseeMotion(place);
    vector_.x = Wrap(foreseen_.x + value);
    return value;
  }
  Part part = {.column = place.column,
               .row = place.row,
               .columns = place.columns,
               .rows = place.rows};
  auto reference = int32_t{
      now_->references[place.list][place.row / 2 * 2 + place.column / 2]};
  vector_.y = Wrap(foreseen_.y + value);
  SetMotion(place.list, part, reference, vector_);
  return value;
}

H264Area H264Decoder::AreaOf(size_t plane, size_t x, size_t y, uint32_t width,
                             uint32_t height) {
  H264Plane &to = frame_->planes[plane];
  size_t columns = to.width / slice_.sequence.width;
  size_t rows = to.height / slice_.sequence.frame_height();
  return {.samples = to.samples,
          .start = (row_ * rows + y) * to.width + column_ * columns + x,
          .stride = to.width,
          .width = width,
          .height = height};
}

H264Around H264Decoder::AroundMacroblock() const {
  return {.left = IsUsable(-1, 0),
          .above = IsUsable(0, -1),
          .corner = IsUsable(-1, -1),
          .right = false};
}

// `size` is in 4x4 blocks.
H264Around H264Decoder::AroundBlock(uint32_t column, uint32_t row,
                                    uint32_t size) const {
  auto usable = [&](int32_t x, int32_t y) {
    if (x >= 0 && x < 4 && y >= 0) {
      int32_t block = y * 4 + x;
      return kWhen[static_cast<size_t>(block)] < kWhen[row * 4 + column];
    }
    if (x >= 4 && y >= 0) return false;
    return IsUsable(x < 0 ? -1 : x >= 4 ? 1 : 0, y < 0 ? -1 : 0);
  };
  auto x = static_cast<int32_t>(column);
  auto y = static_cast<int32_t>(row);
  return {.left = usable(x - 1, y),
          .above = usable(x, y - 1),
          .corner = usable(x - 1, y - 1),
          .right = usable(x + static_cast<int32_t>(size), y - 1)};
}

void H264Decoder::Predict(const H264Motion &motion, size_t plane, int32_t left,
                          int32_t top, uint32_t width, uint32_t height,
                          Parts &parts) const {
  std::array<Samples16, 2> &from = parts.lists;
  std::array<bool, 2> uses = {};
  for (size_t list = 0; list < 2; ++list) {
    if (motion.references[list] < 0) continue;
    uses[list] = true;
    const H264Plane &other =
        lists_[list][static_cast<size_t>(motion.references[list])]
            .frame->planes[plane];
    H264Vector vector = motion.vectors[list];
    H264Area area = {
        .samples = from[list], .stride = 16, .width = width, .height = height};
    if (plane == 0) {
      SampleH264Luma(other, left * 4 + vector.x, top * 4 + vector.y, bits(0),
                     area);
    } else {
      // A quarter of a luma sample is an eighth of one of chroma where that has
      // half as many.
      int32_t down = slice_.sequence.chroma == 1 ? 1 : 2;
      SampleH264Chroma(other, left * 8 + vector.x, top * 8 + vector.y * down,
                       area);
    }
  }
  const H264Parameters &parameters = slice_.parameters;
  bool is_b = slice_.header.type == H264SliceType::kB;
  bool is_both = uses[0] && uses[1];
  bool is_explicit = is_b ? parameters.weighs_b == 1 : parameters.weighs_p;
  H264Weighing weighing;
  if (is_explicit) {
    weighing.shift = slice_.header.weight_bits[plane == 0 ? 0 : 1];
    for (size_t list = 0; list < 2; ++list) {
      if (!uses[list]) continue;
      const H264Weight &weight =
          slice_.header
              .weights[list][static_cast<size_t>(motion.references[list])];
      weighing.weights[list] = weight.weights[plane];
      weighing.offsets[list] = weight.offsets[plane] * (1 << (bits(plane) - 8));
    }
  } else if (is_both && parameters.weighs_b == 2) {
    int32_t second = implicit_[static_cast<size_t>(motion.references[0])]
                              [static_cast<size_t>(motion.references[1])];
    weighing = {.weights = {64 - second, second}, .shift = 5};
  }
  H264Area area = {
      .samples = parts.both, .stride = 16, .width = width, .height = height};
  if (is_both) {
    WeighH264(from[0], from[1], weighing, bits(plane), area);
  } else {
    size_t list = uses[0] ? 0 : 1;
    WeighH264(from[list], weighing.weights[list], weighing.offsets[list],
              weighing.shift, bits(plane), area);
    from[1 - list] = from[list];
  }
}

void H264Decoder::SampleInter(const H264Motion &motion, size_t plane, size_t x,
                              size_t y, uint32_t width, uint32_t height) {
  H264Area to = AreaOf(plane, x, y, width, height);
  Parts parts;
  Predict(motion, plane, static_cast<int32_t>(to.start % to.stride),
          static_cast<int32_t>(to.start / to.stride), width, height, parts);
  for (size_t row = 0; row < height; ++row) {
    std::ranges::copy(std::span(parts.both).subspan(row * 16, width),
                      to.Row(row).begin());
  }
}

// `size` is in 4x4 blocks, and all of them have the same motion.
void H264Decoder::MakeInterArea(uint32_t column, uint32_t row, uint32_t size) {
  const H264Motion &motion = MotionAt(column, row);
  SampleInter(motion, 0, size_t{column} * 4, size_t{row} * 4, size * 4,
              size * 4);
  if (slice_.sequence.chroma == 0) return;
  uint32_t rows = slice_.sequence.chroma == 1 ? 2 : 4;
  for (size_t plane = 1; plane <= 2; ++plane) {
    SampleInter(motion, plane, size_t{column} * 2, size_t{row} * rows, size * 2,
                size * rows);
  }
}

void H264Decoder::MakeInter() {
  auto is_alike = [&](uint32_t column, uint32_t row, uint32_t size) {
    const H264Motion &first = MotionAt(column, row);
    for (uint32_t i = 0; i < size * size; ++i) {
      const H264Motion &other = MotionAt(column + i % size, row + i / size);
      if (other.vectors != first.vectors ||
          other.references != first.references) {
        return false;
      }
    }
    return true;
  };
  if (is_alike(0, 0, 4)) return MakeInterArea(0, 0, 4);
  for (uint32_t quarter = 0; quarter < 4; ++quarter) {
    uint32_t column = quarter % 2 * 2;
    uint32_t row = quarter / 2 * 2;
    if (is_alike(column, row, 2)) {
      MakeInterArea(column, row, 2);
      continue;
    }
    for (uint32_t i = 0; i < 4; ++i) {
      MakeInterArea(column + i % 2, row + i / 2, 1);
    }
  }
}

void H264Decoder::Foresee(const H264Place &place, H264Block kind) {
  if (kind == H264Block::kChromaDc || kind == H264Block::kChromaAc) {
    PredictChroma();
    if (kind != H264Block::kChromaAc) return;
    if (place.plane == 2) AddChroma(1, chroma_height() / 2);
    AddChroma(place.plane, place.block);
  } else {
    PredictLuma(kind == H264Block::kLumaDc ? 0 : place.block);
  }
}

void H264Decoder::Prepare() {
  if (is_prepared_) return;
  is_prepared_ = true;
  BeginMotion();
  if (now_->type != kH264Intra) {
    int8_t mode =
        now_->is_intra() ? static_cast<int8_t>(H264Mode::kMean) : int8_t{-1};
    for (size_t row = 0; row < 4; ++row) {
      size_t at = (row_ * 4 + row) * frame_->blocks_in_row + column_ * 4;
      std::fill_n(modes_.begin() + static_cast<ptrdiff_t>(at), 4, mode);
    }
  }
  if (now_->is_whole_intra()) {
    auto mode = static_cast<H264WholeMode>((now_->type - kH264Intra - 1) % 4);
    PredictH264Luma(mode, AroundMacroblock(), bits(0), AreaOf(0, 0, 0, 16, 16));
  } else if (!now_->is_intra()) {
    MakeInter();
  }
}

H264Area H264Decoder::LumaArea(uint32_t block) {
  uint32_t size = now_->has_8x8 ? 8 : 4;
  return AreaOf(0, size_t{ColumnOf(block)} * 4, size_t{RowOf(block)} * 4, size,
                size);
}

void H264Decoder::PredictLuma(uint32_t block) {
  Prepare();
  while (block >= luma_end_) {
    if (luma_end_ > 0) AddLuma(luma_end_ - luma_step());
    if (luma_end_ == 16) {
      // Its last one has its coefficients too.
      luma_end_ = kAllOfLuma;
      return;
    }
    uint32_t next = luma_end_;
    luma_end_ += luma_step();
    // The others are predicted as a whole.
    if (!now_->is_intra() || now_->is_whole_intra()) continue;
    uint32_t column = ColumnOf(next);
    uint32_t row = RowOf(next);
    int8_t mode =
        modes_[(row_ * 4 + row) * frame_->blocks_in_row + column_ * 4 + column];
    PredictH264Block(static_cast<H264Mode>(mode),
                     AroundBlock(column, row, now_->has_8x8 ? 2 : 1), bits(0),
                     LumaArea(next));
  }
}

void H264Decoder::AddLuma(uint32_t block) {
  bool is_intra = now_->is_intra();
  bool is_whole = now_->is_whole_intra();
  int32_t quantizer = quantizer_ + 6 * static_cast<int32_t>(bits(0) - 8);
  if (is_whole && block == 0) {
    luma_dc_ = TransformH264LumaDc(contents_.luma_dc, scales_, quantizer);
  }
  int32_t dc =
      is_whole ? luma_dc_[size_t{RowOf(block)} * 4 + ColumnOf(block)] : 0;
  if ((contents_.has_luma >> block & 1) == 0 && dc == 0) return;
  auto luma =
      std::span(std::as_const(contents_.luma)).subspan(size_t{block} * 16);
  if (now_->has_8x8) {
    AddH264Block8x8(luma.first<64>(), scales_, is_intra ? 0 : 1, quantizer,
                    bits(0), LumaArea(block));
  } else {
    AddH264Block4x4(luma.first<16>(),
                    is_whole ? std::optional(dc) : std::nullopt, scales_,
                    is_intra ? 0 : 3, quantizer, bits(0), LumaArea(block));
  }
}

void H264Decoder::PredictChroma() {
  // All of luma, with its coefficients.
  PredictLuma(16);
  if (has_chroma_ || slice_.sequence.chroma == 0) return;
  has_chroma_ = true;
  if (!now_->is_intra()) return;
  static constexpr std::array<H264WholeMode, 4> kModes = {
      H264WholeMode::kMean, H264WholeMode::kHorizontal,
      H264WholeMode::kVertical, H264WholeMode::kPlane};
  for (size_t plane = 1; plane <= 2; ++plane) {
    PredictH264Chroma(kModes[now_->chroma_mode], AroundMacroblock(),
                      bits(plane), AreaOf(plane, 0, 0, 8, chroma_height()));
  }
}

void H264Decoder::AddChroma(size_t plane, size_t end) {
  size_t &begin = chroma_end_[plane - 1];
  // A macroblock may have such coefficients where the picture has no chroma.
  if (slice_.sequence.chroma == 0 || now_->chroma == 0 || begin >= end) return;
  int32_t quantizer =
      H264ChromaQuantizer(quantizer_,
                          slice_.parameters.chroma_quantizers[plane - 1],
                          bits(plane)) +
      6 * static_cast<int32_t>(bits(plane) - 8);
  size_t kind = (now_->is_intra() ? 0 : 3) + plane;
  size_t blocks = chroma_height() / 2;
  std::array<int32_t, 8> dc = TransformH264ChromaDc(
      std::span(contents_.chroma_dc[plane - 1]).first(blocks), scales_, kind,
      quantizer);
  std::span<const int32_t, 128> chroma = contents_.chroma[plane - 1];
  for (size_t block = std::exchange(begin, end); block < end; ++block) {
    AddH264Block4x4(chroma.subspan(block * 16).first<16>(), dc[block], scales_,
                    kind, quantizer, bits(plane),
                    AreaOf(plane, block % 2 * 4, block / 2 * 4, 4, 4));
  }
}

void H264Decoder::MakeSamples() {
  H264Bits from(contents_.samples);
  for (size_t plane = 0; plane < 3; ++plane) {
    if (frame_->planes[plane].samples.empty()) continue;
    H264Area area = plane == 0 ? AreaOf(0, 0, 0, 16, 16)
                               : AreaOf(plane, 0, 0, 8, chroma_height());
    for (size_t y = 0; y < area.height; ++y) {
      for (uint16_t &sample : area.Row(y)) {
        sample = static_cast<uint16_t>(from.Bits(bits(plane)));
      }
    }
  }
}

bool H264Decoder::EndOfSlice(const H264Place &, bool value) {
  Prepare();
  bool is_samples = now_->type == kH264Samples;
  if (is_samples) {
    MakeSamples();
  } else {
    PredictChroma();
    AddChroma(1, chroma_height() / 2);
    AddChroma(2, chroma_height() / 2);
  }
  const H264SliceHeader &header = slice_.header;
  // The standard says 0 for samples (8.7.2.2), but x264 and FFmpeg take the
  // lowest quantizer that there is. It is x264 that predicted from its
  // pictures.
  int32_t lowest = -6 * static_cast<int32_t>(slice_.sequence.luma_bits - 8);
  // Not before: a macroblock that comes twice must not know itself.
  edges_[macroblock_] = {
      .slice = slices_,
      .is_intra = now_->is_intra(),
      .has_8x8 = now_->has_8x8,
      .has_coefficients = now_->has_ac[0],
      .quantizer = is_samples ? lowest : quantizer_,
      .mode = header.deblocking,
      .offsets = {header.deblocking_offsets[0] * 2,
                  header.deblocking_offsets[1] * 2},
      .chroma_quantizers = slice_.parameters.chroma_quantizers};
  now_ = nullptr;
  return value;
}

}  // namespace refold
