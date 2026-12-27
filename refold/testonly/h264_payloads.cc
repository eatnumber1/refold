// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h264_payloads.h"

#include <cstddef>
#include <cstdint>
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

std::vector<uint8_t> SequencePayload(const H264Sequence &sequence) {
  H264PayloadBits out;
  // High for 4:2:0 of 8 bits, which every decoder takes, and else High 4:2:2.
  bool is_plain = sequence.chroma == 1 && sequence.luma_bits == 8;
  out.Bits(is_plain ? 100 : 122, 8).Bits(0, 8).Bits(40, 8).Unsigned(0);
  out.Unsigned(sequence.chroma);
  if (sequence.chroma == 3) out.Bit(sequence.separate_planes);
  out.Unsigned(sequence.luma_bits - 8).Unsigned(sequence.chroma_bits - 8);
  out.Bits(0, 2);
  out.Unsigned(sequence.frame_number_bits - 4);
  out.Unsigned(0).Unsigned(sequence.order_bits - 4);
  out.Unsigned(4).Bits(0, 1);  // it keeps four pictures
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
  out.Signed(parameters.quantizer - 26).Signed(0).Signed(0);
  out.Bit(parameters.has_deblocking).Bits(0, 1);
  out.Bit(parameters.has_redundant_pictures);
  return out.Bit(parameters.has_8x8).Bits(0, 1).Signed(0).Payload();
}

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
  out.Bits(place.order, slice.sequence.order_bits);
  if (slice.parameters.has_redundant_pictures) out.Unsigned(0);
  bool is_b = header.type == H264SliceType::kB;
  if (is_b) out.Bits(1, 1);  // direct motion follows from what is around
  if (header.type != H264SliceType::kI) {
    out.Bits(1, 1).Unsigned(header.references[0] - 1);
    if (is_b) out.Unsigned(header.references[1] - 1);
    out.Bits(0, is_b ? 2 : 1);
  }
  if (place.reference != 0) out.Bits(0, place.unit_type == 5 ? 2 : 1);
  if (slice.parameters.has_cabac && header.type != H264SliceType::kI) {
    out.Unsigned(header.context_table - 1);
  }
  out.Signed(header.quantizer - slice.parameters.quantizer);
  if (slice.parameters.has_deblocking) out.Unsigned(1);
  return out;
}

}  // namespace refold
