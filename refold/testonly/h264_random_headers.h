// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Headers of H.264 slices with numbers that no stream should have, for all that
// the pictures depend on.
#ifndef REFOLD_TESTONLY_H264_RANDOM_HEADERS_H_
#define REFOLD_TESTONLY_H264_RANDOM_HEADERS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "refold/h264_headers.h"

namespace refold {

class H264RandomHeaders {
 public:
  explicit H264RandomHeaders(std::mt19937 &random) : random_(random) {}

  // Makes it another slice, of pictures of another size or kind now and then.
  void Change(H264ParameterSets::Slice &slice) {
    if (Below(4) == 0) ChooseSequence(slice.sequence);
    ChooseParameters(slice.parameters);
    ChooseHeader(slice);
  }

 private:
  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  int32_t UpTo(int32_t most) {
    return static_cast<int32_t>(Below(static_cast<uint32_t>(2 * most + 1))) -
           most;
  }
  // Any number, or a small one.
  int32_t Any() {
    return Below(2) == 0 ? UpTo(3) : static_cast<int32_t>(random_());
  }

  void ChooseSequence(H264Sequence &sequence) {
    sequence.width = 1 + Below(4);
    sequence.height = 1 + Below(4);
    sequence.chroma = Below(3);
    sequence.luma_bits = 8 + Below(7);
    sequence.chroma_bits = 8 + Below(7);
    sequence.direct_8x8 = Below(2) == 0;
    sequence.most_references = Below(17);
    sequence.frame_number_bits = 4 + Below(13);
    sequence.order_type = Below(3);
    sequence.order_bits = 4 + Below(13);
    sequence.order_offset = Any();
    sequence.bottom_offset = Any();
    sequence.order_offsets.clear();
    for (uint32_t count = Below(4); count > 0; --count) {
      sequence.order_offsets.push_back(Any());
    }
  }

  void ChooseParameters(H264Parameters &parameters) {
    parameters.has_8x8 = Below(2) == 0;
    parameters.has_constrained_intra = Below(2) == 0;
    parameters.weighs_p = Below(2) == 0;
    parameters.weighs_b = Below(3);
    parameters.chroma_quantizers = {UpTo(12), UpTo(12)};
    parameters.scaling.reset();
    if (Below(2) == 0) return;
    parameters.scaling.emplace().small[Below(6)].emplace().fill(255);
    parameters.scaling->large[Below(2)].emplace().fill(255);
  }

  std::vector<H264Step> Steps(uint32_t operations) {
    std::vector<H264Step> steps(Below(4));
    for (H264Step &step : steps) {
      step = {
          .operation = Below(operations),
          .number = Below(4) == 0 ? static_cast<uint32_t>(random_()) : Below(4),
          .second = Below(3)};
    }
    return steps;
  }

  void ChooseHeader(H264ParameterSets::Slice &slice) {
    H264SliceHeader &header = slice.header;
    const H264Sequence &sequence = slice.sequence;
    header.type = std::array{H264SliceType::kI, H264SliceType::kP,
                             H264SliceType::kB}[Below(3)];
    header.context_table = header.type == H264SliceType::kI ? 0 : 1 + Below(3);
    header.first_macroblock = Below(sequence.width * sequence.height);
    header.quantizer =
        static_cast<int32_t>(Below(52 + 6 * (sequence.luma_bits - 8))) -
        6 * static_cast<int32_t>(sequence.luma_bits - 8);
    header.is_reference = Below(3) != 0;
    header.idr.reset();
    if (Below(8) == 0) header.idr = Below(2);
    header.is_long_term = Below(2) == 0;
    header.frame_number = Below(1U << sequence.frame_number_bits);
    header.order = Below(1U << sequence.order_bits);
    header.order_deltas = {Any(), Any()};
    header.is_direct_spatial = Below(2) == 0;
    header.markings.reset();
    if (Below(2) == 0) header.markings = Steps(7);
    header.deblocking = Below(3);
    header.deblocking_offsets = {UpTo(6), UpTo(6)};
    header.weight_bits = {Below(8), Below(8)};
    for (size_t list = 0; list < 2; ++list) {
      header.references[list] = 1 + Below(32);
      header.reorderings[list] = Steps(3);
      header.weights[list].assign(header.references[list], {});
      for (H264Weight &weight : header.weights[list]) {
        for (size_t plane = 0; plane < 3; ++plane) {
          weight.weights[plane] = static_cast<int32_t>(Below(257)) - 128;
          weight.offsets[plane] = static_cast<int32_t>(Below(256)) - 128;
        }
      }
    }
  }

  std::mt19937 &random_;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_H264_RANDOM_HEADERS_H_
