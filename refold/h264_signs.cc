// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_signs.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "refold/h264_frame.h"
#include "refold/h264_history.h"
#include "refold/h264_transform.h"

namespace refold {
namespace {

// The waves of the transforms, in 1,024ths: by how many there are in the row,
// and by sample.
constexpr std::array<std::array<int32_t, 4>, 4> kWaves4 = {{
    {512, 512, 512, 512},
    {669, 277, -277, -669},
    {512, -512, -512, 512},
    {277, -669, 669, -277},
}};
constexpr std::array<std::array<int32_t, 8>, 8> kWaves8 = {{
    {362, 362, 362, 362, 362, 362, 362, 362},
    {502, 426, 284, 100, -100, -284, -426, -502},
    {473, 196, -196, -473, -473, -196, 196, 473},
    {426, -100, -502, -284, 284, 502, 100, -426},
    {362, -362, -362, 362, 362, -362, -362, 362},
    {284, -502, 100, 426, -426, -100, 502, -284},
    {196, -473, 473, -196, -196, 473, -473, 196},
    {100, -284, 426, -502, 502, -426, 284, -100},
}};

int32_t WaveOf(size_t side, size_t wave, size_t at) {
  // A chroma DC has the waves of two blocks of 4 beside each other.
  if (side == 2) return wave == 0 || at < 4 ? 362 : -362;
  return side == 4 ? kWaves4[wave][at] : kWaves8[wave][at];
}

}  // namespace

void H264Signs::SetEdge(const Row &misses, Row &edge) {
  size_t samples = side_ == 4 ? 4 : 8;
  for (size_t wave = 0; wave < side_; ++wave) {
    int64_t sum = 0;
    for (size_t at = 0; at < samples; ++at) {
      sum += int64_t{misses[at]} * WaveOf(side_, wave, at);
    }
    edge[wave] = static_cast<int32_t>(
        std::clamp<int64_t>(sum * 256 / step_, -(1 << 24), 1 << 24));
  }
}

bool H264Signs::BeginBlock(const H264Place &place, H264Block kind) {
  decoder_.Foresee(place, kind);
  above_ = {};
  left_ = {};
  unevenness_ = 0;
  if (kind == H264Block::kLumaDc) return false;
  if (place.plane != 0 && slice_.sequence.chroma != 1) return false;
  static constexpr std::array<int32_t, 6> kSteps = {160, 180, 202,
                                                    226, 254, 285};
  int32_t quantizer = decoder_.quantizer();
  uint32_t bits = slice_.sequence.luma_bits;
  if (place.plane != 0) {
    bits = slice_.sequence.chroma_bits;
    quantizer = H264ChromaQuantizer(
        quantizer, slice_.parameters.chroma_quantizers[place.plane - 1], bits);
  }
  quantizer = std::max(quantizer + 6 * (static_cast<int32_t>(bits) - 8), 0);
  step_ = int64_t{kSteps[static_cast<size_t>(quantizer % 6)]}
          << (quantizer / 6);
  side_ = kind == H264Block::kLuma8x8    ? 8
          : kind == H264Block::kChromaDc ? 2
                                         : 4;
  size_t plane = place.plane;
  const H264Frame &frame = *decoder_.frame();
  const H264Plane &from = frame.planes[plane];
  size_t in_block = side_ == 4 ? 4 : 8;
  size_t column = 0;
  size_t row = 0;
  size_t size = plane == 0 ? 16 : 8;
  if (plane == 0) {
    column = kH264Columns[place.block];
    row = kH264Rows[place.block];
  } else if (side_ == 4) {
    column = place.block % 2;
    row = place.block / 2;
  }
  size_t width = slice_.sequence.width;
  size_t x = place.macroblock % width * size + column * 4;
  size_t y = place.macroblock / width * size + row * 4;
  bool has_above = row > 0 || place.above != nullptr;
  bool has_left = column > 0 || place.left != nullptr;
  auto sample = [&](size_t at_x, size_t at_y) {
    return static_cast<int32_t>(from.samples[at_y * from.width + at_x]);
  };
  // The first guess: what the prediction misses beside the block, it misses in
  // it too. That is known if it can be carried on over the edge.
  std::array<Row, 2> above = {};
  std::array<Row, 2> left = {};
  if (place.now->is_intra()) {
    for (size_t i = 0; i < in_block; ++i) {
      if (has_above) {
        above[0][i] = sample(x + i, y - 1) - sample(x + i, y);
        above[1][i] = above[0][i] + sample(x + i, y - 1) - sample(x + i, y - 2);
      }
      if (has_left) {
        left[0][i] = sample(x - 1, y + i) - sample(x, y + i);
        left[1][i] = left[0][i] + sample(x - 1, y + i) - sample(x - 2, y + i);
      }
    }
  } else {
    size_t motion_column = plane == 0 ? x / 4 : x / 2;
    size_t motion_row = plane == 0 ? y / 4 : y / 2;
    const H264Motion &motion =
        frame.motion[motion_row * frame.blocks_in_row + motion_column];
    auto at_x = static_cast<int32_t>(x);
    auto at_y = static_cast<int32_t>(y);
    auto along = static_cast<uint32_t>(in_block);
    H264Decoder::Parts parts;
    if (has_above) {
      decoder_.Predict(motion, plane, at_x, at_y - 1, along, 1, parts);
      for (size_t i = 0; i < in_block; ++i) {
        above[0][i] = sample(x + i, y - 1) - parts.both[i];
        above[1][i] = sample(x + i, y - 1) - sample(x + i, y);
      }
    }
    if (has_left) {
      decoder_.Predict(motion, plane, at_x - 1, at_y, 1, along, parts);
      for (size_t i = 0; i < in_block; ++i) {
        left[0][i] = sample(x - 1, y + i) - parts.both[i * 16];
        left[1][i] = sample(x - 1, y + i) - sample(x, y + i);
      }
    }
  }
  int64_t sum = 0;
  for (size_t i = 0; i < in_block; ++i) {
    sum += std::abs(above[0][i]) + std::abs(left[0][i]);
  }
  unevenness_ = static_cast<int32_t>(sum * 32'768 / step_);
  for (size_t guess = 0; guess < 2; ++guess) {
    SetEdge(above[guess], above_[guess]);
    SetEdge(left[guess], left_[guess]);
  }
  return true;
}

H264Signs::Fit H264Signs::Of(size_t column, size_t row, int32_t level) const {
  Fit fit;
  int64_t across = int64_t{level} * WaveOf(side_, row, 0);
  int64_t down = int64_t{level} * WaveOf(side_, column, 0);
  auto product = [](int64_t size, int64_t edge) {
    return static_cast<int32_t>(
        std::clamp<int64_t>(size * edge / 1024, -(1 << 28), 1 << 28));
  };
  for (size_t guess = 0; guess < 2; ++guess) {
    fit.above[guess] = product(across, above_[guess][column]);
    fit.left[guess] = product(down, left_[guess][row]);
  }
  return fit;
}

void H264Signs::Learn(size_t column, size_t row, int32_t value) {
  int32_t limited = std::clamp(value, -(1 << 12), 1 << 12);
  for (size_t guess = 0; guess < 2; ++guess) {
    above_[guess][column] -= limited * WaveOf(side_, row, 0);
    left_[guess][row] -= limited * WaveOf(side_, column, 0);
  }
}

}  // namespace refold
