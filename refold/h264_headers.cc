// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_headers.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/algorithm/container.h"

namespace refold {
namespace {

// The profiles whose sequence has a chroma format (7.3.2.1.1).
constexpr auto kHighProfiles = std::to_array<uint32_t>(
    {44, 83, 86, 100, 110, 118, 122, 128, 134, 135, 138, 139, 244});

void SkipScalingList(H264Bits &bits, uint32_t size) {
  int32_t last = 8;
  int32_t next = 8;
  for (uint32_t i = 0; i < size && bits.ok(); ++i) {
    // Of the difference only the low 8 bits count.
    if (next != 0) next = (last + (bits.Signed() & 0xFF)) & 0xFF;
    if (next != 0) last = next;
  }
}

void SkipScalingLists(H264Bits &bits, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    if (bits.Bit()) SkipScalingList(bits, i < 6 ? 16 : 64);
  }
}

// After the number of the set.
std::optional<H264Sequence> ReadSequence(H264Bits &bits, uint32_t profile) {
  H264Sequence sequence;
  if (absl::c_linear_search(kHighProfiles, profile)) {
    sequence.chroma = bits.Unsigned();
    if (sequence.chroma > 3) return std::nullopt;
    if (sequence.chroma == 3) sequence.separate_planes = bits.Bit();
    uint32_t luma = bits.Unsigned();
    uint32_t chroma = bits.Unsigned();
    if (luma > 6 || chroma > 6) return std::nullopt;
    sequence.luma_bits = 8 + luma;
    sequence.chroma_bits = 8 + chroma;
    // qpprime_y_zero_transform_bypass changes no syntax.
    bits.Bit();
    if (bits.Bit()) SkipScalingLists(bits, sequence.chroma == 3 ? 12 : 8);
  }
  uint32_t frame_number_bits = bits.Unsigned();
  sequence.order_type = bits.Unsigned();
  if (frame_number_bits > 12 || sequence.order_type > 2) return std::nullopt;
  sequence.frame_number_bits = 4 + frame_number_bits;
  if (sequence.order_type == 0) {
    uint32_t order_bits = bits.Unsigned();
    if (order_bits > 12) return std::nullopt;
    sequence.order_bits = 4 + order_bits;
  } else if (sequence.order_type == 1) {
    sequence.has_no_order_deltas = bits.Bit();
    bits.Signed();
    bits.Signed();
    uint32_t offsets = bits.Unsigned();
    if (offsets > 255) return std::nullopt;
    for (uint32_t i = 0; i < offsets; ++i) bits.Signed();
  }
  bits.Unsigned();  // max_num_ref_frames
  bits.Bit();       // gaps_in_frame_num_value_allowed_flag
  uint32_t width = bits.Unsigned();
  uint32_t height = bits.Unsigned();
  // More than any level has (table A-1).
  if (width >= 1056 || height >= 1056) return std::nullopt;
  if ((width + 1) * (height + 1) > 139264) return std::nullopt;
  sequence.width = width + 1;
  sequence.height = height + 1;
  sequence.has_fields = !bits.Bit();
  if (sequence.has_fields) sequence.has_field_pairs = bits.Bit();
  sequence.direct_8x8 = bits.Bit();
  if (!bits.ok()) return std::nullopt;
  return sequence;
}

void SkipReordering(H264Bits &bits) {
  if (!bits.Bit()) return;
  while (bits.ok() && bits.Unsigned() != 3) bits.Unsigned();
}

void SkipWeights(H264Bits &bits, const H264Sequence &sequence,
                 const H264SliceHeader &header) {
  bits.Unsigned();
  if (sequence.chroma != 0) bits.Unsigned();
  for (uint32_t pictures : header.references) {
    for (uint32_t i = 0; i < pictures; ++i) {
      if (bits.Bit()) {
        bits.Signed();
        bits.Signed();
      }
      if (sequence.chroma != 0 && bits.Bit()) {
        for (int number = 0; number < 4; ++number) bits.Signed();
      }
    }
  }
}

// dec_ref_pic_marking
void SkipMarking(H264Bits &bits, uint32_t unit_type) {
  if (unit_type == 5) {
    bits.Bits(2);
    return;
  }
  if (!bits.Bit()) return;
  while (bits.ok()) {
    uint32_t operation = bits.Unsigned();
    if (operation == 0) return;
    if (operation != 5) bits.Unsigned();
    if (operation == 3) bits.Unsigned();
  }
}

}  // namespace

bool H264Bits::Bit() {
  if (at_ / 8 >= bytes_.size()) {
    ok_ = false;
    return false;
  }
  bool bit = (bytes_[at_ / 8] >> (7 - at_ % 8) & 1) != 0;
  ++at_;
  return bit;
}

uint32_t H264Bits::Bits(uint32_t count) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) value = value << 1 | (Bit() ? 1 : 0);
  return value;
}

uint32_t H264Bits::Unsigned() {
  uint32_t zeros = 0;
  while (ok_ && !Bit()) ++zeros;
  if (zeros > 31) ok_ = false;
  if (!ok_) return 0;
  uint32_t rest = Bits(zeros);
  return ok_ ? (uint32_t{1} << zeros) - 1 + rest : 0;
}

int32_t H264Bits::Signed() {
  uint32_t code = Unsigned();
  int32_t half = static_cast<int32_t>(code / 2);
  return code % 2 == 1 ? half + 1 : -half;
}

bool H264Bits::HasMore() const {
  size_t size = bytes_.size();
  while (size > 0 && bytes_[size - 1] == 0) --size;
  if (size == 0) return false;
  auto after = static_cast<size_t>(std::countr_zero(bytes_[size - 1]));
  return at_ < size * 8 - 1 - after;
}

void H264ParameterSets::Read(uint32_t unit_type,
                             std::span<const uint8_t> payload) {
  H264Bits bits(payload);
  if (unit_type == 7) {
    uint32_t profile = bits.Bits(8);
    bits.Bits(16);
    uint32_t number = bits.Unsigned();
    if (!bits.ok()) return;
    sequences_.erase(number);
    std::optional<H264Sequence> sequence = ReadSequence(bits, profile);
    if (sequence.has_value() && number < 32) sequences_[number] = *sequence;
    return;
  }
  if (unit_type != 8) return;
  uint32_t number = bits.Unsigned();
  if (!bits.ok()) return;
  parameters_.erase(number);
  H264Parameters set;
  set.sequence = bits.Unsigned();
  set.has_cabac = bits.Bit();
  set.has_order_delta = bits.Bit();
  set.has_slice_groups = bits.Unsigned() != 0;
  if (!set.has_slice_groups) {
    for (uint32_t &pictures : set.references) {
      uint32_t others = bits.Unsigned();
      if (others > 31) return;
      pictures = others + 1;
    }
    set.weighs_p = bits.Bit();
    set.weighs_b = bits.Bits(2);
    int32_t quantizer = bits.Signed();
    if (quantizer < -62 || quantizer > 25) return;
    set.quantizer = 26 + quantizer;
    bits.Signed();  // pic_init_qs_minus26
    bits.Signed();  // chroma_qp_index_offset
    set.has_deblocking = bits.Bit();
    bits.Bit();  // constrained_intra_pred_flag
    set.has_redundant_pictures = bits.Bit();
    if (bits.HasMore()) set.has_8x8 = bits.Bit();
  }
  if (bits.ok() && number < 256) parameters_[number] = set;
}

void H264ParameterSets::Take(const H264ParameterSets &other) {
  for (const auto &[id, set] : other.sequences_) sequences_[id] = set;
  for (const auto &[id, set] : other.parameters_) parameters_[id] = set;
}

std::optional<H264ParameterSets::Slice> H264ParameterSets::ReadSlice(
    uint32_t unit_type, uint32_t reference,
    std::span<const uint8_t> payload) const {
  H264Bits bits(payload);
  Slice slice;
  H264SliceHeader &header = slice.header;
  header.first_macroblock = bits.Unsigned();
  uint32_t type = bits.Unsigned();
  // SP and SI, or no type.
  if (type > 9 || type % 5 > 2) return std::nullopt;
  header.type = static_cast<H264SliceType>(type % 5);
  bool is_b = header.type == H264SliceType::kB;
  bool is_i = header.type == H264SliceType::kI;

  header.picture_set = bits.Unsigned();
  auto parameters = parameters_.find(header.picture_set);
  if (parameters == parameters_.end()) return std::nullopt;
  slice.parameters = parameters->second;
  const H264Parameters &set = slice.parameters;
  auto sequence = sequences_.find(set.sequence);
  if (sequence == sequences_.end()) return std::nullopt;
  slice.sequence = sequence->second;
  const H264Sequence &whole = slice.sequence;
  if (whole.separate_planes || set.has_slice_groups ||
      set.has_redundant_pictures) {
    return std::nullopt;
  }

  header.frame_number = bits.Bits(whole.frame_number_bits);
  if (whole.has_fields) {
    header.is_field = bits.Bit();
    if (header.is_field) bits.Bit();  // bottom_field_flag
  }
  if (unit_type == 5) bits.Unsigned();  // idr_pic_id
  bool has_order_delta = set.has_order_delta && !header.is_field;
  if (whole.order_type == 0) {
    bits.Bits(whole.order_bits);
    if (has_order_delta) bits.Signed();
  } else if (whole.order_type == 1 && !whole.has_no_order_deltas) {
    bits.Signed();
    if (has_order_delta) bits.Signed();
  }
  if (is_b) bits.Bit();  // direct_spatial_mv_pred_flag
  size_t lists = is_i ? 0 : is_b ? 2 : 1;
  for (size_t i = 0; i < lists; ++i) header.references[i] = set.references[i];
  if (lists > 0 && bits.Bit()) {
    for (size_t i = 0; i < lists; ++i) {
      uint32_t others = bits.Unsigned();
      if (others > 31) return std::nullopt;
      header.references[i] = others + 1;
    }
  }
  for (size_t i = 0; i < lists; ++i) SkipReordering(bits);
  if ((set.weighs_p && lists == 1) || (set.weighs_b == 1 && is_b)) {
    SkipWeights(bits, whole, header);
  }
  if (reference != 0) SkipMarking(bits, unit_type);
  if (set.has_cabac && !is_i) {
    uint32_t table = bits.Unsigned();
    if (table > 2) return std::nullopt;
    header.context_table = table + 1;
  }
  int32_t change = bits.Signed();
  if (change < -113 || change > 113) return std::nullopt;
  header.quantizer = set.quantizer + change;
  auto lowest = -6 * static_cast<int32_t>(whole.luma_bits - 8);
  if (header.quantizer < lowest || header.quantizer > 51) return std::nullopt;
  if (set.has_deblocking && bits.Unsigned() != 1) {
    bits.Signed();
    bits.Signed();
  }
  if (!bits.ok()) return std::nullopt;
  header.data_bit = bits.position();
  return slice;
}

}  // namespace refold
