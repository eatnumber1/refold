// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Foresees the signs of a block's coefficients from the picture around it: the
// sign that makes the block go on smoothly from what is above it and to its
// left is the likely one.
//
// All is done in whole numbers, and stored data depends on all of it.
#ifndef REFOLD_H264_SIGNS_H_
#define REFOLD_H264_SIGNS_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/h264_decoder.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

class H264Signs {
 public:
  // Must outlive this.
  explicit H264Signs(H264Decoder &decoder) : decoder_(decoder) {}

  void Begin(const H264ParameterSets::Slice &slice) { slice_ = slice; }
  // Before the signs of a block, whose elements before the coefficients the
  // decoder has. False if nothing is foreseen of this kind.
  bool BeginBlock(const H264Place &place, H264Block kind);

  // How well a coefficient with a plus goes with each edge, in 1,024ths, by
  // two guesses of what the edge should be. Less than 0 is for a minus.
  struct Fit {
    std::array<int32_t, 2> above = {};
    std::array<int32_t, 2> left = {};
  };
  // Of a coefficient of this size at (column, row) of the block.
  Fit Of(size_t column, size_t row, int32_t level) const;
  // The coefficient, once it is known.
  void Learn(size_t column, size_t row, int32_t value);
  // How uneven the edges are, on the average, in 1,024ths of a step.
  int32_t unevenness() const { return unevenness_; }

 private:
  using Row = std::array<int32_t, 8>;

  // Takes what an edge misses, in samples, by the place along it.
  void SetEdge(const Row &misses, Row &edge);

  H264Decoder &decoder_;
  H264ParameterSets::Slice slice_;
  size_t side_ = 0;
  // Of samples between two values of a coefficient, in 256ths.
  int64_t step_ = 0;
  int32_t unevenness_ = 0;
  // By guess: the edges as waves along them, in 1,024ths of a step, less those
  // of the coefficients that are known.
  std::array<Row, 2> above_ = {};
  std::array<Row, 2> left_ = {};
};

}  // namespace refold

#endif  // REFOLD_H264_SIGNS_H_
