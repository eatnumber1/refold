// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_headers.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/algorithm/container.h"

namespace refold {
namespace {

// The profiles whose sequence has a chroma format (7.3.2.1.1).
constexpr auto kHighProfiles = std::to_array<uint32_t>(
    {44, 83, 86, 100, 110, 118, 122, 128, 134, 135, 138, 139, 244});

// What stands for a list that says no more than that it is the default one
// (tables 7-3 and 7-4): of intra, and of motion.
constexpr std::array<std::array<uint8_t, 16>, 2> kSmallScaling = {
    {{6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42},
     {10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34}}};
constexpr std::array<std::array<uint8_t, 64>, 2> kLargeScaling = {
    {{6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
      23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
      27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
      31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42},
     {9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
      21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
      24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
      27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35}}};

template <size_t kSize>
std::array<uint8_t, kSize> ReadScalingList(
    H264Bits &bits, const std::array<uint8_t, kSize> &standard) {
  std::array<uint8_t, kSize> list = {};
  int32_t last = 8;
  int32_t next = 8;
  for (size_t i = 0; i < kSize && bits.ok(); ++i) {
    // Of the difference only the low 8 bits count.
    if (next != 0) next = (last + (bits.Signed() & 0xFF)) & 0xFF;
    if (next == 0 && i == 0) return standard;
    if (next != 0) last = next;
    list[i] = static_cast<uint8_t>(last);
  }
  return list;
}

// Those after the first `count` are not there.
H264Scaling ReadScaling(H264Bits &bits, size_t count) {
  H264Scaling scaling;
  for (size_t i = 0; i < count; ++i) {
    if (!bits.Bit()) continue;
    if (i < 6) {
      scaling.small[i] = ReadScalingList(bits, kSmallScaling[i / 3]);
    } else {
      // Those after the second are for chroma of 4:4:4.
      std::array<uint8_t, 64> list =
          ReadScalingList(bits, kLargeScaling[i % 2]);
      if (i < 8) scaling.large[i - 6] = list;
    }
  }
  return scaling;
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
    sequence.may_skip_transform = bits.Bit();
    if (bits.Bit()) {
      sequence.scaling = ReadScaling(bits, sequence.chroma == 3 ? 12 : 8);
    }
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
    sequence.order_offset = bits.Signed();
    sequence.bottom_offset = bits.Signed();
    uint32_t offsets = bits.Unsigned();
    if (offsets > 255) return std::nullopt;
    for (uint32_t i = 0; i < offsets; ++i) {
      sequence.order_offsets.push_back(bits.Signed());
    }
  }
  sequence.most_references = bits.Unsigned();
  bits.Bit();  // gaps_in_frame_num_value_allowed_flag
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

// There may be far more steps than make sense; only this many are kept.
constexpr size_t kMostSteps = 66;

std::vector<H264Step> ReadReordering(H264Bits &bits) {
  std::vector<H264Step> steps;
  if (!bits.Bit()) return steps;
  while (bits.ok()) {
    H264Step step = {.operation = bits.Unsigned()};
    if (step.operation == 3) break;
    step.number = bits.Unsigned();
    if (steps.size() < kMostSteps) steps.push_back(step);
  }
  return steps;
}

void ReadWeights(H264Bits &bits, const H264Sequence &sequence,
                 H264SliceHeader &header) {
  bool has_chroma = sequence.chroma != 0;
  header.weight_bits[0] = bits.Unsigned();
  if (has_chroma) header.weight_bits[1] = bits.Unsigned();
  auto one = [&](size_t plane) {
    uint32_t shift = header.weight_bits[plane == 0 ? 0 : 1];
    return shift < 8 ? 1 << shift : 0;
  };
  for (size_t list = 0; list < 2; ++list) {
    for (uint32_t i = 0; i < header.references[list]; ++i) {
      H264Weight weight = {.weights = {one(0), one(1), one(2)}};
      bool has_luma = bits.Bit();
      if (has_luma) {
        weight.weights[0] = bits.Signed();
        weight.offsets[0] = bits.Signed();
      }
      if (has_chroma && bits.Bit()) {
        for (size_t plane = 1; plane <= 2; ++plane) {
          weight.weights[plane] = bits.Signed();
          weight.offsets[plane] = bits.Signed();
        }
      }
      header.weights[list].push_back(weight);
    }
  }
}

// dec_ref_pic_marking
void ReadMarking(H264Bits &bits, H264SliceHeader &header) {
  if (header.idr.has_value()) {
    bits.Bit();  // no_output_of_prior_pics_flag
    header.is_long_term = bits.Bit();
    return;
  }
  if (!bits.Bit()) return;
  header.markings.emplace();
  while (bits.ok()) {
    H264Step step = {.operation = bits.Unsigned()};
    if (step.operation == 0) return;
    if (step.operation != 5) step.number = bits.Unsigned();
    if (step.operation == 3) step.second = bits.Unsigned();
    if (header.markings->size() < kMostSteps) header.markings->push_back(step);
  }
}

}  // namespace

H264Scaling H264DefaultScaling() {
  H264Scaling scaling;
  for (size_t i = 0; i < 6; ++i) scaling.small[i] = kSmallScaling[i / 3];
  for (size_t i = 0; i < 2; ++i) scaling.large[i] = kLargeScaling[i];
  return scaling;
}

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
    set.chroma_quantizers.fill(bits.Signed());
    set.has_deblocking = bits.Bit();
    set.has_constrained_intra = bits.Bit();
    set.has_redundant_pictures = bits.Bit();
    if (bits.HasMore()) {
      set.has_8x8 = bits.Bit();
      if (!bits.ok()) return;
      // The walk needs none of the rest, so it may be cut off.
      if (bits.Bit()) set.scaling = ReadScaling(bits, set.has_8x8 ? 8 : 6);
      set.chroma_quantizers[1] = bits.Signed();
      if (number < 256) parameters_[number] = set;
      return;
    }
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
  header.is_reference = reference != 0;
  if (unit_type == 5) header.idr = bits.Unsigned();
  bool has_order_delta = set.has_order_delta && !header.is_field;
  if (whole.order_type == 0) {
    header.order = bits.Bits(whole.order_bits);
    if (has_order_delta) header.order_deltas[1] = bits.Signed();
  } else if (whole.order_type == 1 && !whole.has_no_order_deltas) {
    header.order_deltas[0] = bits.Signed();
    if (has_order_delta) header.order_deltas[1] = bits.Signed();
  }
  if (is_b) header.is_direct_spatial = bits.Bit();
  size_t lists = is_i ? 0 : is_b ? 2 : 1;
  for (size_t i = 0; i < lists; ++i) header.references[i] = set.references[i];
  if (lists > 0 && bits.Bit()) {
    for (size_t i = 0; i < lists; ++i) {
      uint32_t others = bits.Unsigned();
      if (others > 31) return std::nullopt;
      header.references[i] = others + 1;
    }
  }
  for (size_t i = 0; i < lists; ++i) {
    header.reorderings[i] = ReadReordering(bits);
  }
  if ((set.weighs_p && lists == 1) || (set.weighs_b == 1 && is_b)) {
    ReadWeights(bits, whole, header);
  }
  if (reference != 0) ReadMarking(bits, header);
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
  if (set.has_deblocking) {
    header.deblocking = bits.Unsigned();
    if (header.deblocking != 1) {
      header.deblocking_offsets = {bits.Signed(), bits.Signed()};
    }
  }
  if (!bits.ok()) return std::nullopt;
  header.data_bit = bits.position();
  return slice;
}

}  // namespace refold
