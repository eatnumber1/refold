// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_prediction.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/h264_frame.h"

namespace refold {
namespace {

uint16_t Clip(int32_t value, uint32_t bits) {
  return static_cast<uint16_t>(std::clamp(value, 0, (1 << bits) - 1));
}

// The samples beside a block. -1 is the corner for both.
class Edge {
 public:
  explicit Edge(const H264Area &block) : block_(block) {}
  int32_t Above(int32_t x) const { return block_.At(x, -1); }
  int32_t Left(int32_t y) const { return block_.At(-1, y); }

 private:
  const H264Area &block_;
};

// Each row is made apart from the block first: then the compiler knows that no
// value hangs on another, and makes several at once.
template <uint32_t kWidth, class Value>
void FillRows(const H264Area &block, Value value) {
  for (uint32_t y = 0; y < block.height; ++y) {
    std::array<uint16_t, kWidth> row;
    for (uint32_t x = 0; x < kWidth; ++x) {
      row[x] = static_cast<uint16_t>(
          value(static_cast<int32_t>(x), static_cast<int32_t>(y)));
    }
    std::ranges::copy(row, block.Row(y).begin());
  }
}

template <class Value>
void Fill(const H264Area &block, Value value) {
  switch (block.width) {
    case 1:
      return FillRows<1>(block, value);
    case 2:
      return FillRows<2>(block, value);
    case 4:
      return FillRows<4>(block, value);
    case 8:
      return FillRows<8>(block, value);
    default:
      return FillRows<16>(block, value);
  }
}

// The mean of the samples on one side or both, or a half if there are none.
// Both sides have `size`, a power of 2.
int32_t Mean(int32_t above, int32_t left, const H264Around &around,
             int32_t size, uint32_t bits) {
  if (around.above && around.left) return (above + left + size) / (2 * size);
  if (around.above) return (above + size / 2) / size;
  if (around.left) return (left + size / 2) / size;
  return 1 << (bits - 1);
}

// The samples around a 4x4 or 8x8 block in one row: up its left side, the
// corner at 0, and along above it and to the right.
class Line {
 public:
  Line(const H264Around &around, const H264Area &block);
  int32_t operator[](int32_t at) const {
    int32_t place = at + kMost;
    return at_[static_cast<size_t>(place)];
  }
  // Between two and at one, smoothed.
  int32_t Two(int32_t at) const {
    return ((*this)[at] + (*this)[at + 1] + 1) >> 1;
  }
  int32_t Three(int32_t at) const {
    return ((*this)[at - 1] + 2 * (*this)[at] + (*this)[at + 1] + 2) >> 2;
  }

 private:
  static constexpr int32_t kMost = 8;
  int32_t &At(int32_t at) {
    int32_t place = at + kMost;
    return at_[static_cast<size_t>(place)];
  }
  void Smooth(const H264Around &around);

  std::array<int32_t, 3 * kMost + 1> at_ = {};
};

Line::Line(const H264Around &around, const H264Area &block) {
  Edge edge(block);
  auto size = static_cast<int32_t>(block.width);
  if (around.corner) At(0) = edge.Above(-1);
  for (int32_t i = 0; i < size; ++i) {
    if (around.left) At(-1 - i) = edge.Left(i);
    if (!around.above) continue;
    At(1 + i) = edge.Above(i);
    At(1 + size + i) = edge.Above(around.right ? size + i : size - 1);
  }
  if (size == kMost) Smooth(around);
}

// 8.3.2.2.1
void Line::Smooth(const H264Around &around) {
  Line from = *this;
  if (around.above) {
    for (int32_t i = 2; i < 16; ++i) At(i) = from.Three(i);
    At(1) = around.corner ? from.Three(1) : (3 * from[1] + from[2] + 2) >> 2;
    At(16) = (from[15] + 3 * from[16] + 2) >> 2;
  }
  if (around.left) {
    for (int32_t i = 2; i < 8; ++i) At(-i) = from.Three(-i);
    At(-1) =
        around.corner ? from.Three(-1) : (3 * from[-1] + from[-2] + 2) >> 2;
    At(-8) = (from[-7] + 3 * from[-8] + 2) >> 2;
  }
  if (!around.corner) return;
  if (around.above && around.left) {
    At(0) = from.Three(0);
  } else if (around.above || around.left) {
    At(0) = (3 * from[0] + from[around.above ? 1 : -1] + 2) >> 2;
  }
}

int32_t DownLeft(const Line &line, int32_t size, int32_t x, int32_t y) {
  if (x + y < 2 * size - 2) return line.Three(x + y + 2);
  return (line[2 * size - 1] + 3 * line[2 * size] + 2) >> 2;
}

int32_t HorizontalUp(const Line &line, int32_t size, int32_t x, int32_t y) {
  int32_t from = y + x / 2;
  if (from >= size - 1) return line[-size];
  if (x % 2 == 0) return line.Two(-2 - from);
  if (from == size - 2) return (line[1 - size] + 3 * line[-size] + 2) >> 2;
  return line.Three(-2 - from);
}

// Along the direction that is steeper than the diagonal. For the other one the
// line and the block are turned over: `side` is -1.
int32_t Steep(const Line &line, int32_t side, int32_t along, int32_t across) {
  int32_t twice = 2 * along - across;
  int32_t at = along - across / 2;
  // The first is between two samples, which for the turned line are counted
  // from the other end.
  if (twice >= 0 && twice % 2 == 0) {
    return line.Two(side > 0 ? at : -at - 1);
  }
  if (twice >= -1) return line.Three(side * std::max(at, 0));
  return line.Three(side * (2 * along - across + 1));
}

// The modes that go through 8.3.3.4 and 8.3.4.4.
void Plane(const H264Area &block, uint32_t bits) {
  Edge edge(block);
  // The slope along a side: its samples are weighed by their distance from the
  // middle.
  auto slope = [](uint32_t size, auto side) {
    auto half = static_cast<int32_t>(size / 2);
    int32_t sum = 0;
    for (int32_t i = 1; i <= half; ++i) {
      sum += i * (side(half - 1 + i) - side(half - 1 - i));
    }
    return size == 16 ? (5 * sum + 32) >> 6 : (34 * sum + 32) >> 6;
  };
  int32_t right = slope(block.width, [&](int32_t x) { return edge.Above(x); });
  int32_t down = slope(block.height, [&](int32_t y) { return edge.Left(y); });
  auto columns = static_cast<int32_t>(block.width);
  auto rows = static_cast<int32_t>(block.height);
  int32_t middle = 16 * (edge.Left(rows - 1) + edge.Above(columns - 1));
  Fill(block, [&](int32_t x, int32_t y) {
    return Clip((middle + right * (x - columns / 2 + 1) +
                 down * (y - rows / 2 + 1) + 16) >>
                    5,
                bits);
  });
}

int32_t SumAbove(const Edge &edge, int32_t from, int32_t count) {
  int32_t sum = 0;
  for (int32_t i = 0; i < count; ++i) sum += edge.Above(from + i);
  return sum;
}
int32_t SumLeft(const Edge &edge, int32_t from, int32_t count) {
  int32_t sum = 0;
  for (int32_t i = 0; i < count; ++i) sum += edge.Left(from + i);
  return sum;
}

// Those of a plane that a block at (x, y) needs, with some more to each side.
// Outside of the plane are the samples of its edge.
constexpr uint32_t kBefore = 2;
constexpr uint32_t kAfter = 3;
constexpr uint32_t kMostSide = 16 + kBefore + kAfter;
using Patch = std::array<std::array<int32_t, kMostSide>, kMostSide>;

void Cut(const H264Plane &plane, int32_t x, int32_t y, uint32_t width,
         uint32_t height, Patch &patch) {
  auto most_x = static_cast<int32_t>(plane.width) - 1;
  auto most_y = static_cast<int32_t>(plane.height) - 1;
  for (uint32_t j = 0; j < height; ++j) {
    auto at =
        static_cast<size_t>(std::clamp(y + static_cast<int32_t>(j), 0, most_y));
    std::span<const uint16_t> row =
        std::span(plane.samples).subspan(at * plane.width, plane.width);
    if (x >= 0 && x + static_cast<int32_t>(width) - 1 <= most_x) {
      std::ranges::copy(row.subspan(static_cast<size_t>(x), width),
                        patch[j].begin());
      continue;
    }
    for (uint32_t i = 0; i < width; ++i) {
      patch[j][i] = row[static_cast<size_t>(
          std::clamp(x + static_cast<int32_t>(i), 0, most_x))];
    }
  }
}

// Writes the samples of a plane from (x, y) on. False if some are outside of it:
// then nothing was written.
bool Copy(const H264Plane &plane, int32_t x, int32_t y, const H264Area &block) {
  if (x < 0 || y < 0) return false;
  auto from_x = static_cast<size_t>(x);
  auto from_y = static_cast<size_t>(y);
  if (from_x + block.width > plane.width ||
      from_y + block.height > plane.height) {
    return false;
  }
  for (size_t j = 0; j < block.height; ++j) {
    std::ranges::copy(
        std::span(plane.samples)
            .subspan((from_y + j) * plane.width + from_x, block.width),
        block.Row(j).begin());
  }
  return true;
}

int32_t SixTaps(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e,
                int32_t f) {
  return a - 5 * b + 20 * c + 20 * d - 5 * e + f;
}

}  // namespace

void PredictH264Block(H264Mode mode, const H264Around &around, uint32_t bits,
                      const H264Area &block) {
  Line line(around, block);
  auto size = static_cast<int32_t>(block.width);
  switch (mode) {
    case H264Mode::kVertical:
      return Fill(block, [&](int32_t x, int32_t) { return line[1 + x]; });
    case H264Mode::kHorizontal:
      return Fill(block, [&](int32_t, int32_t y) { return line[-1 - y]; });
    case H264Mode::kMean: {
      int32_t above = 0;
      int32_t left = 0;
      for (int32_t i = 1; i <= size; ++i) {
        above += line[i];
        left += line[-i];
      }
      int32_t mean = Mean(above, left, around, size, bits);
      return Fill(block, [&](int32_t, int32_t) { return mean; });
    }
    case H264Mode::kDownLeft:
      return Fill(block, [&](int32_t x, int32_t y) {
        return DownLeft(line, size, x, y);
      });
    case H264Mode::kDownRight:
      return Fill(block,
                  [&](int32_t x, int32_t y) { return line.Three(x - y); });
    case H264Mode::kVerticalRight:
      return Fill(block,
                  [&](int32_t x, int32_t y) { return Steep(line, 1, x, y); });
    case H264Mode::kHorizontalDown:
      return Fill(block,
                  [&](int32_t x, int32_t y) { return Steep(line, -1, y, x); });
    case H264Mode::kVerticalLeft:
      return Fill(block, [&](int32_t x, int32_t y) {
        int32_t at = x + y / 2 + 1;
        return y % 2 == 0 ? line.Two(at) : line.Three(at + 1);
      });
    case H264Mode::kHorizontalUp:
      return Fill(block, [&](int32_t x, int32_t y) {
        return HorizontalUp(line, size, x, y);
      });
  }
}

void PredictH264Luma(H264WholeMode mode, const H264Around &around,
                     uint32_t bits, const H264Area &block) {
  Edge edge(block);
  auto size = static_cast<int32_t>(block.width);
  auto rows = static_cast<int32_t>(block.height);
  bool may_use = mode == H264WholeMode::kMean ||
                 (mode == H264WholeMode::kVertical ? around.above
                  : mode == H264WholeMode::kHorizontal
                      ? around.left
                      : around.above && around.left && around.corner);
  if (!may_use) {
    return Fill(block, [](int32_t, int32_t) { return 0; });
  }
  switch (mode) {
    case H264WholeMode::kVertical:
      return Fill(block, [&](int32_t x, int32_t) { return edge.Above(x); });
    case H264WholeMode::kHorizontal:
      return Fill(block, [&](int32_t, int32_t y) { return edge.Left(y); });
    case H264WholeMode::kPlane:
      return Plane(block, bits);
    case H264WholeMode::kMean:
      break;
  }
  int32_t above = around.above ? SumAbove(edge, 0, size) : 0;
  int32_t left = around.left ? SumLeft(edge, 0, rows) : 0;
  int32_t mean = Mean(above, left, around, size, bits);
  Fill(block, [&](int32_t, int32_t) { return mean; });
}

void PredictH264Chroma(H264WholeMode mode, const H264Around &around,
                       uint32_t bits, const H264Area &block) {
  if (mode != H264WholeMode::kMean) {
    return PredictH264Luma(mode, around, bits, block);
  }
  Edge edge(block);
  // Each 4x4 block has a mean of its own (8.3.4.1-3).
  for (uint32_t y = 0; y < block.height; y += 4) {
    for (uint32_t x = 0; x < block.width; x += 4) {
      H264Around use = around;
      // Those that are at only one side take that side if they can.
      if (x > 0 && y == 0 && around.above) use.left = false;
      if (x == 0 && y > 0 && around.left) use.above = false;
      auto column = static_cast<int32_t>(x);
      auto row = static_cast<int32_t>(y);
      int32_t above = use.above ? SumAbove(edge, column, 4) : 0;
      int32_t left = use.left ? SumLeft(edge, row, 4) : 0;
      int32_t mean = Mean(above, left, use, 4, bits);
      Fill({.samples = block.samples,
            .start = block.start + y * block.stride + x,
            .stride = block.stride,
            .width = 4,
            .height = 4},
           [&](int32_t, int32_t) { return mean; });
    }
  }
}

void SampleH264Luma(const H264Plane &plane, int32_t x, int32_t y, uint32_t bits,
                    const H264Area &block) {
  if ((x & 3) == 0 && (y & 3) == 0 && Copy(plane, x >> 2, y >> 2, block)) {
    return;
  }
  Patch patch;
  Cut(plane, (x >> 2) - int32_t{kBefore}, (y >> 2) - int32_t{kBefore},
      block.width + kBefore + kAfter, block.height + kBefore + kAfter, patch);
  auto whole = [&](size_t i, size_t j) {
    return patch[j + kBefore][i + kBefore];
  };
  // Between two samples of a row, or of a column, before it is rounded.
  auto between_columns = [&](size_t i, size_t j) {
    const std::array<int32_t, kMostSide> &at = patch[j];
    return SixTaps(at[i], at[i + 1], at[i + 2], at[i + 3], at[i + 4],
                   at[i + 5]);
  };
  auto in_row = [&](size_t i, size_t j) {
    return Clip((between_columns(i, j + kBefore) + 16) >> 5, bits);
  };
  auto in_column = [&](size_t i, size_t j) {
    auto at = [&](size_t row) { return patch[j + row][i + kBefore]; };
    return Clip((SixTaps(at(0), at(1), at(2), at(3), at(4), at(5)) + 16) >> 5,
                bits);
  };
  // In the middle of four.
  std::array<std::array<int32_t, 16>, kMostSide> rows;
  auto in_middle = [&](size_t i, size_t j) {
    auto at = [&](size_t row) { return rows[j + row][i]; };
    return Clip((SixTaps(at(0), at(1), at(2), at(3), at(4), at(5)) + 512) >> 10,
                bits);
  };
  auto quarter_x = static_cast<uint32_t>(x & 3);
  auto quarter_y = static_cast<uint32_t>(y & 3);
  // Which whole sample, row or column is nearer.
  size_t right = quarter_x == 3 ? 1 : 0;
  size_t down = quarter_y == 3 ? 1 : 0;
  auto write = [&](auto value) {
    Fill(block, [&](int32_t i, int32_t j) {
      return value(static_cast<size_t>(i), static_cast<size_t>(j));
    });
  };
  auto mean = [&](auto one, auto other) {
    write(
        [&](size_t i, size_t j) { return (one(i, j) + other(i, j) + 1) >> 1; });
  };
  auto near_whole = [&](size_t i, size_t j) {
    return whole(i + right, j + down);
  };
  auto near_row = [&](size_t i, size_t j) { return in_row(i, j + down); };
  auto near_column = [&](size_t i, size_t j) {
    return in_column(i + right, j);
  };
  if ((quarter_x == 2 && quarter_y != 0) ||
      (quarter_y == 2 && quarter_x != 0)) {
    for (size_t j = 0; j < block.height + kBefore + kAfter; ++j) {
      for (size_t i = 0; i < block.width; ++i) {
        rows[j][i] = between_columns(i, j);
      }
    }
    if (quarter_x == 2 && quarter_y == 2) return write(in_middle);
    if (quarter_x == 2) return mean(in_middle, near_row);
    return mean(in_middle, near_column);
  }
  if (quarter_x == 0 && quarter_y == 0) return write(whole);
  if (quarter_y == 0) {
    if (quarter_x == 2) return write(in_row);
    return mean(in_row, near_whole);
  }
  if (quarter_x == 0) {
    if (quarter_y == 2) return write(in_column);
    return mean(in_column, near_whole);
  }
  mean(near_row, near_column);
}

void SampleH264Chroma(const H264Plane &plane, int32_t x, int32_t y,
                      const H264Area &block) {
  if ((x & 7) == 0 && (y & 7) == 0 && Copy(plane, x >> 3, y >> 3, block)) {
    return;
  }
  Patch patch;
  Cut(plane, x >> 3, y >> 3, block.width + 1, block.height + 1, patch);
  int32_t right = x & 7;
  int32_t down = y & 7;
  Fill(block, [&](int32_t i, int32_t j) {
    auto row = static_cast<size_t>(j);
    auto column = static_cast<size_t>(i);
    auto at = [&](size_t across, size_t along) {
      return patch[row + along][column + across];
    };
    return ((8 - right) * (8 - down) * at(0, 0) +
            right * (8 - down) * at(1, 0) + (8 - right) * down * at(0, 1) +
            right * down * at(1, 1) + 32) >>
           6;
  });
}

void WeighH264(std::span<const uint16_t> from, int32_t weight, int32_t offset,
               uint32_t shift, uint32_t bits, const H264Area &block) {
  if (weight == 1 && offset == 0 && shift == 0) {
    for (uint32_t y = 0; y < block.height; ++y) {
      std::ranges::copy(from.subspan(y * block.stride, block.width),
                        block.Row(y).begin());
    }
    return;
  }
  int32_t half = shift == 0 ? 0 : 1 << (shift - 1);
  Fill(block, [&](int32_t x, int32_t y) {
    int32_t sample =
        from[static_cast<size_t>(y) * block.stride + static_cast<size_t>(x)];
    return Clip(((sample * weight + half) >> shift) + offset, bits);
  });
}

void WeighH264(std::span<const uint16_t> first,
               std::span<const uint16_t> second, const H264Weighing &weighing,
               uint32_t bits, const H264Area &block) {
  int32_t offset = (weighing.offsets[0] + weighing.offsets[1] + 1) >> 1;
  Fill(block, [&](int32_t x, int32_t y) {
    size_t at = static_cast<size_t>(y) * block.stride + static_cast<size_t>(x);
    int32_t sum =
        first[at] * weighing.weights[0] + second[at] * weighing.weights[1];
    return Clip(
        ((sum + (1 << weighing.shift)) >> (weighing.shift + 1)) + offset, bits);
  });
}

}  // namespace refold
