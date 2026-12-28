// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_deblocking.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "refold/h264_frame.h"
#include "refold/h264_transform.h"

namespace refold {
namespace {

// Tables 8-16 and 8-17, by indexA or indexB. Of the last one by bS, from 1 on.
constexpr std::array<uint8_t, 52> kAlpha = {
    0,  0,  0,  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,  0,  0,  4,   4,   5,   6,   7,   8,   9,   10,  12,  13,
    15, 17, 20, 22,  25,  28,  32,  36,  40,  45,  50,  56,  63,
    71, 80, 90, 101, 113, 127, 144, 162, 182, 203, 226, 255, 255};
constexpr std::array<uint8_t, 52> kBeta = {
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, 2,  2,
    2,  3,  3,  3,  3,  4,  4,  4,  6,  6,  7,  7,  8,  8,  9,  9, 10, 10,
    11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18};
constexpr std::array<std::array<uint8_t, 3>, 52> kMostChange = {
    {{0, 0, 0},    {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},
     {0, 0, 0},    {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},
     {0, 0, 0},    {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},
     {0, 0, 0},    {0, 0, 0},   {0, 0, 1},   {0, 0, 1},   {0, 0, 1},
     {0, 0, 1},    {0, 1, 1},   {0, 1, 1},   {1, 1, 1},   {1, 1, 1},
     {1, 1, 1},    {1, 1, 1},   {1, 1, 2},   {1, 1, 2},   {1, 1, 2},
     {1, 1, 2},    {1, 2, 3},   {1, 2, 3},   {2, 2, 3},   {2, 2, 4},
     {2, 3, 4},    {2, 3, 4},   {3, 3, 5},   {3, 4, 6},   {3, 4, 6},
     {4, 5, 7},    {4, 5, 8},   {4, 6, 9},   {5, 7, 10},  {6, 8, 11},
     {6, 8, 13},   {7, 10, 14}, {8, 11, 16}, {9, 12, 18}, {10, 13, 20},
     {11, 15, 23}, {13, 17, 25}}};

bool AreFar(H264Vector one, H264Vector other) {
  return std::abs(one.x - other.x) >= 4 || std::abs(one.y - other.y) >= 4;
}

// Whether two blocks are predicted from different samples (8.7.2.1).
bool Differ(const H264Motion &one, const H264Motion &other) {
  bool is_same = one.pictures == other.pictures;
  bool is_turned = one.pictures[0] == other.pictures[1] &&
                   one.pictures[1] == other.pictures[0];
  if (!is_same && !is_turned) return true;
  // The vector of a list that is not used is 0 in both.
  bool same_far = AreFar(one.vectors[0], other.vectors[0]) ||
                  AreFar(one.vectors[1], other.vectors[1]);
  bool turned_far = AreFar(one.vectors[0], other.vectors[1]) ||
                    AreFar(one.vectors[1], other.vectors[0]);
  if (is_same && is_turned) return same_far && turned_far;
  return is_same ? same_far : turned_far;
}

// What an edge is smoothed by.
struct Limits {
  int32_t alpha = 0;
  int32_t beta = 0;
  const std::array<uint8_t, 3> *most = nullptr;
  uint32_t bits = 8;
};

Limits LimitsOf(int32_t quantizer, const H264Edges &macroblock, uint32_t bits) {
  auto index = [&](size_t i) {
    return static_cast<size_t>(
        std::clamp(quantizer + macroblock.offsets[i], 0, 51));
  };
  return {.alpha = kAlpha[index(0)] << (bits - 8),
          .beta = kBeta[index(1)] << (bits - 8),
          .most = &kMostChange[index(0)],
          .bits = bits};
}

// Rows of samples across an edge that have the same bS: two of chroma, or four
// of any. They are worked on beside each other, without a branch for any one of
// them, so that the compiler makes them all at once.
template <size_t kRows>
class Rows {
 public:
  // The samples of a row are `step` apart, and those behind the edge begin at
  // `at`. The rows are `next` apart.
  Rows(std::span<uint16_t> samples, size_t at, size_t step, size_t next)
      : samples_(samples), at_(at), step_(step), next_(next) {}

  // `strength` is bS, from 1 to 4.
  void Smooth(uint32_t strength, bool is_luma, const Limits &limits);

 private:
  using Row = std::array<int32_t, kRows>;

  // The one that is `i` before the edge, or behind it.
  Row Before(size_t i) const { return Load(at_ - (i + 1) * step_); }
  Row Behind(size_t i) const { return Load(at_ + i * step_); }
  void SetBefore(size_t i, const Row &row) { Store(at_ - (i + 1) * step_, row); }
  void SetBehind(size_t i, const Row &row) { Store(at_ + i * step_, row); }
  Row Load(size_t from) const {
    Row row;
    for (size_t i = 0; i < kRows; ++i) row[i] = samples_[from + i * next_];
    return row;
  }
  void Store(size_t to, const Row &row) {
    for (size_t i = 0; i < kRows; ++i) {
      samples_[to + i * next_] = static_cast<uint16_t>(row[i]);
    }
  }
  // One side of the edge where bS is 4: `p` are its samples, `q` the first two
  // of the other side.
  static void SmoothSide(const Row &smoothed, const Row &is_flat,
                         std::array<Row, 4> &p, const std::array<Row, 2> &q);

  std::span<uint16_t> samples_;
  size_t at_;
  size_t step_;
  size_t next_;
};

template <size_t kRows>
void Rows<kRows>::SmoothSide(const Row &smoothed, const Row &is_flat,
                             std::array<Row, 4> &p,
                             const std::array<Row, 2> &q) {
  const std::array<Row, 4> from = p;
  for (size_t i = 0; i < kRows; ++i) {
    int32_t p0 = from[0][i];
    int32_t p1 = from[1][i];
    int32_t p2 = from[2][i];
    int32_t p3 = from[3][i];
    int32_t q0 = q[0][i];
    int32_t q1 = q[1][i];
    int32_t near = is_flat[i] != 0 ? (p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3
                                   : (2 * p1 + p0 + q1 + 2) >> 2;
    int32_t middle = is_flat[i] != 0 ? (p2 + p1 + p0 + q0 + 2) >> 2 : p1;
    int32_t far =
        is_flat[i] != 0 ? (2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3 : p2;
    p[0][i] = smoothed[i] != 0 ? near : p0;
    p[1][i] = smoothed[i] != 0 ? middle : p1;
    p[2][i] = smoothed[i] != 0 ? far : p2;
  }
}

template <size_t kRows>
void Rows<kRows>::Smooth(uint32_t strength, bool is_luma,
                         const Limits &limits) {
  std::array<Row, 4> p = {Before(0), Before(1)};
  std::array<Row, 4> q = {Behind(0), Behind(1)};
  // Each is 1 or 0.
  Row smoothed;
  int32_t any = 0;
  for (size_t i = 0; i < kRows; ++i) {
    smoothed[i] = (std::abs(p[0][i] - q[0][i]) < limits.alpha ? 1 : 0) &
                  (std::abs(p[1][i] - p[0][i]) < limits.beta ? 1 : 0) &
                  (std::abs(q[1][i] - q[0][i]) < limits.beta ? 1 : 0);
    any |= smoothed[i];
  }
  if (any == 0) return;
  Row is_p_flat = {};
  Row is_q_flat = {};
  if (is_luma) {
    p[2] = Before(2);
    q[2] = Behind(2);
    for (size_t i = 0; i < kRows; ++i) {
      is_p_flat[i] = std::abs(p[2][i] - p[0][i]) < limits.beta ? 1 : 0;
      is_q_flat[i] = std::abs(q[2][i] - q[0][i]) < limits.beta ? 1 : 0;
    }
  }
  if (strength == 4) {
    if (is_luma) {
      p[3] = Before(3);
      q[3] = Behind(3);
    }
    for (size_t i = 0; i < kRows; ++i) {
      int32_t is_even =
          std::abs(p[0][i] - q[0][i]) < (limits.alpha >> 2) + 2 ? 1 : 0;
      is_p_flat[i] &= is_even;
      is_q_flat[i] &= is_even;
    }
    const std::array<Row, 2> p_near = {p[0], p[1]};
    SmoothSide(smoothed, is_p_flat, p, {q[0], q[1]});
    SmoothSide(smoothed, is_q_flat, q, p_near);
  } else {
    int32_t most = (*limits.most)[strength - 1] * (1 << (limits.bits - 8));
    int32_t highest = (1 << limits.bits) - 1;
    for (size_t i = 0; i < kRows; ++i) {
      int32_t p0 = p[0][i];
      int32_t p1 = p[1][i];
      int32_t q0 = q[0][i];
      int32_t q1 = q[1][i];
      int32_t both = most + (is_luma ? is_p_flat[i] + is_q_flat[i] : 1);
      int32_t change =
          std::clamp(((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, -both, both);
      int32_t middle = (p0 + q0 + 1) >> 1;
      int32_t p_change =
          std::clamp((p[2][i] + middle - 2 * p1) >> 1, -most, most);
      int32_t q_change =
          std::clamp((q[2][i] + middle - 2 * q1) >> 1, -most, most);
      p[0][i] = smoothed[i] != 0 ? std::clamp(p0 + change, 0, highest) : p0;
      q[0][i] = smoothed[i] != 0 ? std::clamp(q0 - change, 0, highest) : q0;
      p[1][i] = p1 + p_change * (smoothed[i] & is_p_flat[i]);
      q[1][i] = q1 + q_change * (smoothed[i] & is_q_flat[i]);
    }
  }
  SetBefore(0, p[0]);
  SetBehind(0, q[0]);
  if (!is_luma) return;
  SetBefore(1, p[1]);
  SetBehind(1, q[1]);
  if (strength != 4) return;
  SetBefore(2, p[2]);
  SetBehind(2, q[2]);
}

class Deblocker {
 public:
  Deblocker(std::span<const H264Edges> macroblocks,
            std::array<uint32_t, 2> bits, H264Frame &frame)
      : macroblocks_(macroblocks),
        bits_(bits),
        frame_(frame),
        width_(frame.blocks_in_row / 4) {}

  void Run() {
    for (size_t i = 0; i < macroblocks_.size(); ++i) {
      if (macroblocks_[i].slice == 0 || macroblocks_[i].mode == 1) continue;
      for (bool is_down : {false, true}) {
        for (size_t edge = 0; edge < 4; ++edge) Edge(i, is_down, edge);
      }
    }
  }

 private:
  // One of the 4 edges of a macroblock that are 4 samples of luma apart: the
  // left one and those to its right, or the upper one and those below.
  void Edge(size_t at, bool is_down, size_t edge);
  // bS of the four parts of the edge.
  std::array<uint32_t, 4> Strengths(size_t at, size_t other, bool is_down,
                                    size_t edge) const;

  std::span<const H264Edges> macroblocks_;
  std::array<uint32_t, 2> bits_;
  H264Frame &frame_;
  size_t width_;
};

std::array<uint32_t, 4> Deblocker::Strengths(size_t at, size_t other,
                                             bool is_down, size_t edge) const {
  const H264Edges &now = macroblocks_[at];
  const H264Edges &before = macroblocks_[other];
  std::array<uint32_t, 4> strengths = {};
  if (now.is_intra || before.is_intra) {
    strengths.fill(edge == 0 ? 4 : 3);
    return strengths;
  }
  size_t row = at / width_ * 4;
  size_t column = at % width_ * 4;
  for (size_t i = 0; i < 4; ++i) {
    size_t x = is_down ? i : edge;
    size_t y = is_down ? edge : i;
    size_t last = (edge + 3) % 4;
    size_t before_block = is_down ? last * 4 + i : i * 4 + last;
    if ((now.has_coefficients >> (y * 4 + x) & 1) != 0 ||
        (before.has_coefficients >> before_block & 1) != 0) {
      strengths[i] = 2;
      continue;
    }
    size_t block = (row + y) * frame_.blocks_in_row + column + x;
    size_t step = is_down ? frame_.blocks_in_row : 1;
    strengths[i] =
        Differ(frame_.motion[block], frame_.motion[block - step]) ? 1 : 0;
  }
  return strengths;
}

void Deblocker::Edge(size_t at, bool is_down, size_t edge) {
  const H264Edges &now = macroblocks_[at];
  size_t other = at;
  if (edge == 0) {
    if (is_down ? at < width_ : at % width_ == 0) return;
    other = at - (is_down ? width_ : 1);
    if (macroblocks_[other].slice == 0) return;
    if (now.mode == 2 && macroblocks_[other].slice != now.slice) return;
  }
  const H264Edges &before = macroblocks_[other];
  std::array<uint32_t, 4> strengths = Strengths(at, other, is_down, edge);
  if (strengths == std::array<uint32_t, 4>{}) return;
  for (size_t number = 0; number < frame_.planes.size(); ++number) {
    H264Plane &plane = frame_.planes[number];
    if (plane.samples.empty()) continue;
    size_t columns = plane.width / width_;
    size_t rows = plane.height / (frame_.planes[0].height / 16);
    size_t along = is_down ? columns : rows;
    size_t across = is_down ? rows : columns;
    // The blocks of chroma are 4x4 too, so that it has fewer edges if it is
    // smaller.
    if (edge * across % 16 != 0) continue;
    if (number == 0 && now.has_8x8 && edge % 2 == 1) continue;
    size_t from = edge * across / 4;
    uint32_t bits = bits_[number == 0 ? 0 : 1];
    auto quantizer = [&](const H264Edges &macroblock) {
      if (number == 0) return macroblock.quantizer;
      return H264ChromaQuantizer(macroblock.quantizer,
                                 now.chroma_quantizers[number - 1], bits);
    };
    Limits limits =
        LimitsOf((quantizer(now) + quantizer(before) + 1) >> 1, now, bits);
    if (limits.alpha == 0) continue;
    size_t x = at % width_ * columns + (is_down ? 0 : from);
    size_t y = at / width_ * rows + (is_down ? from : 0);
    size_t start = y * plane.width + x;
    size_t step = is_down ? plane.width : 1;
    size_t next = is_down ? 1 : plane.width;
    // Chroma that is half as long has two rows of samples for each bS.
    size_t rows_of_each = along / 4;
    for (size_t i = 0; i < 4; ++i) {
      if (strengths[i] == 0) continue;
      size_t begin = start + i * rows_of_each * next;
      if (rows_of_each == 4) {
        Rows<4>(plane.samples, begin, step, next)
            .Smooth(strengths[i], number == 0, limits);
      } else {
        Rows<2>(plane.samples, begin, step, next)
            .Smooth(strengths[i], number == 0, limits);
      }
    }
  }
}

}  // namespace

void DeblockH264(std::span<const H264Edges> macroblocks, uint32_t luma_bits,
                 uint32_t chroma_bits, H264Frame &frame) {
  Deblocker(macroblocks, {luma_bits, chroma_bits}, frame).Run();
}

}  // namespace refold
