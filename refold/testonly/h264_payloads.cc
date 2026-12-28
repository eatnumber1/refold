// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h264_payloads.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "refold/h264_headers.h"

namespace refold {

H264PayloadBits &H264PayloadBits::Bits(uint32_t value, uint32_t count) {
  while (count-- > 0) {
    if (size_ % 8 == 0) bytes_.push_back(0);
    bytes_.back() |=
        static_cast<uint8_t>((value >> count & 1) << (7 - size_ % 8));
    ++size_;
  }
  return *this;
}

H264PayloadBits &H264PayloadBits::Unsigned(uint32_t value) {
  uint32_t bits = 0;
  while ((value + 1) >> (bits + 1) != 0) ++bits;
  return Bits(0, bits).Bits(value + 1, bits + 1);
}

H264PayloadBits &H264PayloadBits::Signed(int32_t value) {
  return Unsigned(value > 0 ? static_cast<uint32_t>(2 * value - 1)
                            : static_cast<uint32_t>(-2 * value));
}

std::vector<uint8_t> H264PayloadBits::Aligned() const {
  H264PayloadBits whole = *this;
  while (whole.size_ % 8 != 0) whole.Bits(1, 1);
  return whole.bytes_;
}

std::vector<uint8_t> H264PayloadBits::Payload() const {
  H264PayloadBits whole = *this;
  whole.Bits(1, 1);
  return whole.bytes_;
}

namespace {

// Lists of scaling weights, each as the steps between its numbers.
template <size_t kCount, size_t kSize>
void AddScaling(
    const std::array<std::optional<std::array<uint8_t, kSize>>, kCount> &lists,
    const std::array<std::optional<std::array<uint8_t, kSize>>, kCount>
        &standard,
    H264PayloadBits &out) {
  for (size_t i = 0; i < kCount; ++i) {
    const std::optional<std::array<uint8_t, kSize>> &list = lists[i];
    out.Bit(list.has_value());
    if (!list.has_value()) continue;
    if (list == standard[i]) {
      out.Signed(-8);
      continue;
    }
    int32_t last = 8;
    for (uint8_t weight : *list) {
      out.Signed(static_cast<int8_t>(weight - last));
      last = weight;
    }
  }
}

}  // namespace

std::vector<uint8_t> SequencePayload(const H264Sequence &sequence,
                                     bool may_leave_out_pictures) {
  H264PayloadBits out;
  // High for 4:2:0 of 8 bits, which every decoder takes, and else High 4:2:2.
  bool is_plain = sequence.chroma == 1 && sequence.luma_bits == 8;
  out.Bits(is_plain ? 100 : 122, 8).Bits(0, 8).Bits(40, 8).Unsigned(0);
  out.Unsigned(sequence.chroma);
  if (sequence.chroma == 3) out.Bit(sequence.separate_planes);
  out.Unsigned(sequence.luma_bits - 8).Unsigned(sequence.chroma_bits - 8);
  out.Bit(sequence.may_skip_transform).Bit(sequence.scaling.has_value());
  if (sequence.scaling.has_value()) {
    AddScaling(sequence.scaling->small, H264DefaultScaling().small, out);
    AddScaling(sequence.scaling->large, H264DefaultScaling().large, out);
  }
  out.Unsigned(sequence.frame_number_bits - 4);
  out.Unsigned(sequence.order_type);
  if (sequence.order_type == 0) {
    out.Unsigned(sequence.order_bits - 4);
  } else if (sequence.order_type == 1) {
    out.Bit(sequence.has_no_order_deltas);
    out.Signed(sequence.order_offset).Signed(sequence.bottom_offset);
    out.Unsigned(static_cast<uint32_t>(sequence.order_offsets.size()));
    for (int32_t offset : sequence.order_offsets) out.Signed(offset);
  }
  out.Unsigned(sequence.most_references == 0 ? 4 : sequence.most_references);
  out.Bit(may_leave_out_pictures);
  out.Unsigned(sequence.width - 1).Unsigned(sequence.height - 1);
  out.Bit(!sequence.has_fields);
  if (sequence.has_fields) out.Bit(sequence.has_field_pairs);
  out.Bit(sequence.direct_8x8);
  return out.Bits(0, 2).Payload();
}

std::vector<uint8_t> ParametersPayload(const H264Parameters &parameters) {
  H264PayloadBits out;
  out.Unsigned(0).Unsigned(0).Bit(parameters.has_cabac);
  out.Bit(parameters.has_order_delta);
  out.Unsigned(parameters.has_slice_groups ? 1 : 0);
  if (parameters.has_slice_groups) out.Unsigned(0).Unsigned(0).Unsigned(0);
  for (uint32_t pictures : parameters.references) out.Unsigned(pictures - 1);
  out.Bit(parameters.weighs_p).Bits(parameters.weighs_b, 2);
  out.Signed(parameters.quantizer - 26).Signed(0);
  out.Signed(parameters.chroma_quantizers[0]);
  out.Bit(parameters.has_deblocking).Bit(parameters.has_constrained_intra);
  out.Bit(parameters.has_redundant_pictures);
  out.Bit(parameters.has_8x8).Bit(parameters.scaling.has_value());
  if (parameters.scaling.has_value()) {
    AddScaling(parameters.scaling->small, H264DefaultScaling().small, out);
    if (parameters.has_8x8)
      AddScaling(parameters.scaling->large, H264DefaultScaling().large, out);
  }
  return out.Signed(parameters.chroma_quantizers[1]).Payload();
}

namespace {

void AddWeights(const H264ParameterSets::Slice &slice, H264PayloadBits &out) {
  const H264SliceHeader &header = slice.header;
  bool has_chroma = slice.sequence.chroma != 0;
  out.Unsigned(header.weight_bits[0]);
  if (has_chroma) out.Unsigned(header.weight_bits[1]);
  for (const std::vector<H264Weight> &weights : header.weights) {
    for (const H264Weight &weight : weights) {
      for (size_t plane = 0; plane < (has_chroma ? 3 : 1); ++plane) {
        if (plane < 2) out.Bit(true);
        out.Signed(weight.weights[plane]).Signed(weight.offsets[plane]);
      }
    }
  }
}

void AddMarkings(const std::vector<H264Step> &steps, H264PayloadBits &out) {
  for (const H264Step &step : steps) {
    out.Unsigned(step.operation);
    if (step.operation != 5) out.Unsigned(step.number);
    if (step.operation == 3) out.Unsigned(step.second);
  }
  out.Unsigned(0);
}

}  // namespace

H264PayloadBits SliceHeader(const H264ParameterSets::Slice &slice,
                            const H264SlicePlace &place) {
  const H264SliceHeader &header = slice.header;
  H264PayloadBits out;
  out.Unsigned(header.first_macroblock);
  out.Unsigned(static_cast<uint32_t>(header.type)).Unsigned(0);
  if (slice.sequence.separate_planes) out.Bits(0, 2);
  out.Bits(place.frame_number, slice.sequence.frame_number_bits);
  if (slice.sequence.has_fields) {
    out.Bit(header.is_field);
    if (header.is_field) out.Bits(0, 1);
  }
  if (place.unit_type == 5) out.Unsigned(0);
  if (slice.sequence.order_type == 0) {
    out.Bits(place.order, slice.sequence.order_bits);
    if (slice.parameters.has_order_delta) out.Signed(header.order_deltas[1]);
  } else if (slice.sequence.order_type == 1 &&
             !slice.sequence.has_no_order_deltas) {
    out.Signed(header.order_deltas[0]);
    if (slice.parameters.has_order_delta) out.Signed(header.order_deltas[1]);
  }
  if (slice.parameters.has_redundant_pictures) out.Unsigned(0);
  bool is_b = header.type == H264SliceType::kB;
  if (is_b) out.Bit(header.is_direct_spatial);
  if (header.type != H264SliceType::kI) {
    out.Bits(1, 1).Unsigned(header.references[0] - 1);
    if (is_b) out.Unsigned(header.references[1] - 1);
    for (size_t list = 0; list < (is_b ? 2 : 1); ++list) {
      const std::vector<H264Step> &steps = header.reorderings[list];
      out.Bit(!steps.empty());
      if (steps.empty()) continue;
      for (const H264Step &step : steps) {
        out.Unsigned(step.operation).Unsigned(step.number);
      }
      out.Unsigned(3);
    }
    if (is_b ? slice.parameters.weighs_b == 1 : slice.parameters.weighs_p) {
      AddWeights(slice, out);
    }
  }
  if (place.reference != 0 && place.unit_type == 5) {
    out.Bit(false).Bit(header.is_long_term);
  } else if (place.reference != 0) {
    out.Bit(header.markings.has_value());
    if (header.markings.has_value()) AddMarkings(*header.markings, out);
  }
  if (slice.parameters.has_cabac && header.type != H264SliceType::kI) {
    out.Unsigned(header.context_table - 1);
  }
  out.Signed(header.quantizer - slice.parameters.quantizer);
  if (slice.parameters.has_deblocking) {
    out.Unsigned(header.deblocking);
    if (header.deblocking != 1) {
      for (int32_t offset : header.deblocking_offsets) out.Signed(offset);
    }
  }
  return out;
}

std::vector<uint8_t> BeginSlice(H264ParameterSets::Slice &slice,
                                const H264SlicePlace &place) {
  H264PayloadBits bits = SliceHeader(slice, place);
  slice.header.data_bit = bits.size();
  if (!slice.parameters.has_cabac) return bits.bytes();
  std::vector<uint8_t> bytes = bits.Aligned();
  slice.header.data_bit = bytes.size() * 8;
  return bytes;
}

}  // namespace refold
