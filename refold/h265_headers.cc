// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_headers.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "refold/h264_headers.h"

namespace refold {
namespace {

// The codes for numbers are those of H.264.
using Bits = H264Bits;

// sps_max_sub_layers_minus1 and others are less (7.4.3.2.1).
constexpr uint32_t kMostReferenceSets = 64;
constexpr uint32_t kMostLongTerm = 32;
constexpr uint32_t kMostReferences = 16;
constexpr uint32_t kMostSequences = 16;
constexpr uint32_t kMostParameters = 64;
// The most of any level (table A.8 and A.4.1), in blocks of 8x8: more would let
// a few bytes take much memory.
constexpr uint64_t kMostBlocks = 35'651'584 / 64;
constexpr uint32_t kMostSide = 16'888;

// Ceil(Log2(count))
uint32_t BitsFor(size_t count) {
  return count <= 1 ? 0U : static_cast<uint32_t>(std::bit_width(count - 1));
}

void Skip(Bits &bits, uint32_t count) {
  for (; count > 32; count -= 32) bits.Bits(32);
  bits.Bits(count);
}

// profile_tier_level (7.3.3)
void SkipProfile(Bits &bits, uint32_t layers) {
  Skip(bits, 96);
  std::array<bool, 8> has_profile = {};
  std::array<bool, 8> has_level = {};
  for (uint32_t i = 0; i < layers; ++i) {
    has_profile[i] = bits.Bit();
    has_level[i] = bits.Bit();
  }
  if (layers > 0) bits.Bits(2 * (8 - layers));
  for (uint32_t i = 0; i < layers; ++i) {
    if (has_profile[i]) Skip(bits, 88);
    if (has_level[i]) bits.Bits(8);
  }
}

// scaling_list_data (7.3.4)
void SkipScaling(Bits &bits) {
  for (uint32_t size = 0; size < 4; ++size) {
    for (uint32_t matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
      if (!bits.Bit()) {
        bits.Unsigned();
        continue;
      }
      if (size > 1) bits.Signed();
      uint32_t count = std::min(64U, 16U << (2 * size));
      for (uint32_t i = 0; i < count && bits.ok(); ++i) bits.Signed();
    }
  }
}

// The one that is said by how it differs from one before (7.4.8).
std::optional<H265ReferenceSet> ReadSetFrom(Bits &bits,
                                            const H265ReferenceSet &other) {
  bool is_negative = bits.Bit();
  uint32_t size = bits.Unsigned();
  if (size >= 1U << 15) return std::nullopt;
  int32_t move = static_cast<int32_t>(size) + 1;
  if (is_negative) move = -move;
  std::vector<int32_t> distances;
  for (const H265ReferenceSet::Picture &one : other.before) {
    distances.push_back(one.distance);
  }
  for (const H265ReferenceSet::Picture &one : other.after) {
    distances.push_back(one.distance);
  }
  // The picture that the other one is of.
  distances.push_back(0);
  std::vector<H265ReferenceSet::Picture> pictures;
  for (int32_t distance : distances) {
    bool is_used = bits.Bit();
    if (!is_used && !bits.Bit()) continue;
    if (distance + move == 0) continue;
    pictures.push_back({.distance = distance + move, .is_used = is_used});
  }
  std::ranges::sort(pictures, {}, &H265ReferenceSet::Picture::distance);
  H265ReferenceSet set;
  for (const H265ReferenceSet::Picture &one : pictures) {
    if (one.distance < 0) {
      set.before.insert(set.before.begin(), one);
    } else {
      set.after.push_back(one);
    }
  }
  return set;
}

// st_ref_pic_set (7.3.7), after those in `others`. `is_of_slice` if it is in
// the header of one.
std::optional<H265ReferenceSet> ReadReferenceSet(
    Bits &bits, const std::vector<H265ReferenceSet> &others, bool is_of_slice) {
  if (!others.empty() && bits.Bit()) {
    size_t back = is_of_slice ? size_t{bits.Unsigned()} + 1 : 1;
    if (back > others.size()) return std::nullopt;
    std::optional<H265ReferenceSet> set =
        ReadSetFrom(bits, others[others.size() - back]);
    if (set.has_value() &&
        set->before.size() + set->after.size() > kMostReferences) {
      return std::nullopt;
    }
    return set;
  }
  H265ReferenceSet set;
  uint32_t before = bits.Unsigned();
  uint32_t after = bits.Unsigned();
  if (before > kMostReferences || after > kMostReferences - before) {
    return std::nullopt;
  }
  auto read = [&](uint32_t count, int32_t sign,
                  std::vector<H265ReferenceSet::Picture> &pictures) {
    int32_t distance = 0;
    for (uint32_t i = 0; i < count; ++i) {
      // It is less than 2^15 (7.4.8).
      distance += static_cast<int32_t>(bits.Unsigned() % (1U << 15)) + 1;
      pictures.push_back({.distance = sign * distance, .is_used = bits.Bit()});
    }
  };
  read(before, -1, set.before);
  read(after, 1, set.after);
  return set;
}

uint32_t CountUsed(const H265ReferenceSet &set) {
  auto count = [](const std::vector<H265ReferenceSet::Picture> &pictures) {
    return static_cast<uint32_t>(
        std::ranges::count_if(pictures, &H265ReferenceSet::Picture::is_used));
  };
  return count(set.before) + count(set.after);
}

// sub_layer_hrd_parameters (E.2.3)
void SkipLayerBuffers(Bits &bits, uint32_t count, bool has_parts) {
  for (uint32_t i = 0; i < count && bits.ok(); ++i) {
    for (uint32_t number = has_parts ? 4 : 2; number > 0; --number) {
      bits.Unsigned();
    }
    bits.Bit();
  }
}

// hrd_parameters (E.2.2)
void SkipBuffers(Bits &bits, uint32_t layers) {
  bool has_units = bits.Bit();
  bool has_stream = bits.Bit();
  bool has_parts = false;
  if (has_units || has_stream) {
    has_parts = bits.Bit();
    if (has_parts) bits.Bits(19);
    bits.Bits(8);
    if (has_parts) bits.Bits(4);
    bits.Bits(15);
  }
  for (uint32_t i = 0; i <= layers && bits.ok(); ++i) {
    bool is_fixed = bits.Bit() || bits.Bit();
    bool has_low_delay = false;
    if (is_fixed) {
      bits.Unsigned();
    } else {
      has_low_delay = bits.Bit();
    }
    uint32_t count = has_low_delay ? 1 : bits.Unsigned() % 32 + 1;
    if (has_units) SkipLayerBuffers(bits, count, has_parts);
    if (has_stream) SkipLayerBuffers(bits, count, has_parts);
  }
}

void SkipNumbers(Bits &bits, uint32_t count) {
  for (; count > 0; --count) bits.Unsigned();
}

// vui_parameters (E.2.1)
void SkipUsability(Bits &bits, uint32_t layers) {
  constexpr uint32_t kOtherAspect = 255;
  if (bits.Bit() && bits.Bits(8) == kOtherAspect) bits.Bits(32);
  if (bits.Bit()) bits.Bit();
  if (bits.Bit()) {
    bits.Bits(4);
    if (bits.Bit()) bits.Bits(24);
  }
  if (bits.Bit()) SkipNumbers(bits, 2);
  bits.Bits(3);
  if (bits.Bit()) SkipNumbers(bits, 4);
  if (bits.Bit()) {
    Skip(bits, 64);
    if (bits.Bit()) bits.Unsigned();
    if (bits.Bit()) SkipBuffers(bits, layers);
  }
  if (bits.Bit()) {
    bits.Bits(3);
    SkipNumbers(bits, 5);
  }
}

// Whether an extension of a sequence has something that the walk does not know.
bool HasUnknownExtension(Bits &bits) {
  if (!bits.Bit()) return false;
  bool has_range = bits.Bit();
  if (bits.Bits(7) != 0) return true;
  if (!has_range) return false;
  // sps_range_extension (7.3.2.2.2). Which samples a residual is of, how they
  // are smoothed and how fine weights are does not change what is coded.
  constexpr uint32_t kRotates = 1U << 8;
  constexpr uint32_t kDoesNotSmooth = 1U << 3;
  constexpr uint32_t kHasFineWeights = 1U << 2;
  return (bits.Bits(9) & ~(kRotates | kDoesNotSmooth | kHasFineWeights)) != 0;
}

// The sizes of blocks and what else is between the depths of bits and the
// reference sets. False if it is none that may be.
bool ReadBlocks(Bits &bits, H265Sequence &sequence) {
  uint32_t smallest_coding = bits.Unsigned();
  uint32_t tree = bits.Unsigned();
  uint32_t smallest_transform = bits.Unsigned();
  uint32_t largest_transform = bits.Unsigned();
  sequence.motion_depth = bits.Unsigned();
  sequence.intra_depth = bits.Unsigned();
  if (smallest_coding > 3 || tree > 3 || smallest_transform > 3 ||
      largest_transform > 3 || sequence.motion_depth > 4 ||
      sequence.intra_depth > 4) {
    return false;
  }
  sequence.smallest_coding = 3 + smallest_coding;
  sequence.tree = sequence.smallest_coding + tree;
  sequence.smallest_transform = 2 + smallest_transform;
  sequence.largest_transform = sequence.smallest_transform + largest_transform;
  if (sequence.tree < 4 || sequence.tree > 6 ||
      sequence.largest_transform > std::min(sequence.tree, 5U) ||
      sequence.smallest_transform >= sequence.smallest_coding) {
    return false;
  }
  if (bits.Bit() && bits.Bit()) SkipScaling(bits);
  sequence.has_unequal_halves = bits.Bit();
  sequence.has_offsets = bits.Bit();
  sequence.has_samples = bits.Bit();
  if (!sequence.has_samples) return true;
  sequence.luma_sample_bits = bits.Bits(4) + 1;
  sequence.chroma_sample_bits = bits.Bits(4) + 1;
  uint32_t smallest = bits.Unsigned();
  uint32_t more = bits.Unsigned();
  bits.Bit();
  if (smallest > 2 || more > 2) return false;
  sequence.smallest_samples = 3 + smallest;
  sequence.largest_samples = sequence.smallest_samples + more;
  return sequence.largest_samples <= 5;
}

struct NumberedSequence {
  uint32_t id = 0;
  // Nothing if it cannot be read.
  std::optional<H265Sequence> sequence;
};

std::optional<H265Sequence> ReadSequence(Bits &bits, uint32_t layers) {
  H265Sequence sequence;
  sequence.chroma = bits.Unsigned();
  if (sequence.chroma > 3) return std::nullopt;
  if (sequence.chroma == 3) sequence.has_separate_planes = bits.Bit();
  sequence.width = bits.Unsigned();
  sequence.height = bits.Unsigned();
  if (bits.Bit()) SkipNumbers(bits, 4);
  if (sequence.width == 0 || sequence.width > kMostSide ||
      sequence.height == 0 || sequence.height > kMostSide ||
      uint64_t{(sequence.width + 7) / 8} * ((sequence.height + 7) / 8) >
          kMostBlocks) {
    return std::nullopt;
  }
  uint32_t luma = bits.Unsigned();
  uint32_t chroma = bits.Unsigned();
  uint32_t order_bits = bits.Unsigned();
  if (luma > 8 || chroma > 8 || order_bits > 12) return std::nullopt;
  sequence.luma_bits = 8 + luma;
  sequence.chroma_bits = 8 + chroma;
  sequence.order_bits = 4 + order_bits;
  bool has_all_layers = bits.Bit();
  for (uint32_t i = has_all_layers ? 0 : layers; i <= layers; ++i) {
    SkipNumbers(bits, 3);
  }
  if (!ReadBlocks(bits, sequence)) return std::nullopt;
  // Otherwise a block could reach out of the picture (7.4.3.2.1).
  uint32_t of_block = (1U << sequence.smallest_coding) - 1;
  if (((sequence.width | sequence.height) & of_block) != 0) return std::nullopt;
  uint32_t sets = bits.Unsigned();
  if (sets > kMostReferenceSets) return std::nullopt;
  for (uint32_t i = 0; i < sets; ++i) {
    std::optional<H265ReferenceSet> set =
        ReadReferenceSet(bits, sequence.reference_sets, /*is_of_slice=*/false);
    if (!set.has_value()) return std::nullopt;
    sequence.reference_sets.push_back(*std::move(set));
  }
  sequence.has_long_term = bits.Bit();
  if (sequence.has_long_term) {
    uint32_t count = bits.Unsigned();
    if (count > kMostLongTerm) return std::nullopt;
    for (uint32_t i = 0; i < count; ++i) {
      bits.Bits(sequence.order_bits);
      sequence.long_term.push_back(bits.Bit());
    }
  }
  sequence.has_temporal_motion = bits.Bit();
  bits.Bit();  // strong_intra_smoothing_enabled_flag
  if (bits.Bit()) SkipUsability(bits, layers);
  sequence.is_unknown = HasUnknownExtension(bits);
  if (!bits.ok()) return std::nullopt;
  return sequence;
}

std::optional<NumberedSequence> ReadNumberedSequence(
    std::span<const uint8_t> payload) {
  Bits bits(payload);
  bits.Bits(4);
  uint32_t layers = bits.Bits(3);
  bits.Bit();
  if (layers > 6) return std::nullopt;
  SkipProfile(bits, layers);
  uint32_t id = bits.Unsigned();
  if (!bits.ok() || id >= kMostSequences) return std::nullopt;
  return NumberedSequence{.id = id, .sequence = ReadSequence(bits, layers)};
}

bool ReadTiles(Bits &bits, H265Parameters &parameters) {
  uint32_t columns = bits.Unsigned();
  uint32_t rows = bits.Unsigned();
  // Those of level 6.2 (table A.8).
  if (columns >= 20 || rows >= 22) return false;
  parameters.tile_columns = columns + 1;
  parameters.tile_rows = rows + 1;
  parameters.has_equal_tiles = bits.Bit();
  if (!parameters.has_equal_tiles) {
    // No picture is as wide, and the walk looks whether they fit.
    auto read = [&] { return bits.Unsigned() % (1U << 16) + 1; };
    for (uint32_t i = 0; i < columns; ++i) {
      parameters.column_widths.push_back(read());
    }
    for (uint32_t i = 0; i < rows; ++i)
      parameters.row_heights.push_back(read());
  }
  bits.Bit();  // loop_filter_across_tiles_enabled_flag
  return true;
}

// pps_range_extension (7.3.2.3.2), and which others there are.
bool ReadParameterExtensions(Bits &bits, H265Parameters &parameters) {
  bool has_range = bits.Bit();
  parameters.is_unknown = bits.Bits(7) != 0;
  if (!has_range) return true;
  if (parameters.may_skip_transform) {
    uint32_t largest = bits.Unsigned();
    if (largest > 3) return false;
    parameters.largest_skipped_transform = 2 + largest;
  }
  // cross_component_prediction_enabled_flag
  if (bits.Bit()) parameters.is_unknown = true;
  parameters.has_chroma_quantizers = bits.Bit();
  if (parameters.has_chroma_quantizers) {
    parameters.chroma_quantizer_depth = bits.Unsigned();
    uint32_t more = bits.Unsigned();
    if (more > 5) return false;
    parameters.chroma_quantizers = more + 1;
  }
  return true;
}

std::optional<H265Parameters> ReadParameters(Bits &bits) {
  H265Parameters parameters;
  parameters.sequence = bits.Unsigned();
  parameters.has_dependent_slices = bits.Bit();
  parameters.has_output_flag = bits.Bit();
  parameters.extra_header_bits = bits.Bits(3);
  parameters.hides_signs = bits.Bit();
  parameters.has_context_choice = bits.Bit();
  for (uint32_t &references : parameters.references) {
    references = bits.Unsigned() + 1;
    if (references == 0 || references > kMostReferences) return std::nullopt;
  }
  int32_t quantizer = bits.Signed();
  if (quantizer < -74 || quantizer > 25) return std::nullopt;
  parameters.quantizer = 26 + quantizer;
  bits.Bit();  // constrained_intra_pred_flag
  parameters.may_skip_transform = bits.Bit();
  parameters.has_quantizer_changes = bits.Bit();
  if (parameters.has_quantizer_changes) {
    parameters.quantizer_depth = bits.Unsigned();
  }
  bits.Signed();  // pps_cb_qp_offset
  bits.Signed();  // pps_cr_qp_offset
  parameters.has_slice_chroma_quantizers = bits.Bit();
  parameters.weighs_p = bits.Bit();
  parameters.weighs_b = bits.Bit();
  parameters.may_be_lossless = bits.Bit();
  parameters.has_tiles = bits.Bit();
  parameters.has_wavefronts = bits.Bit();
  if (parameters.has_tiles && !ReadTiles(bits, parameters)) return std::nullopt;
  parameters.filters_across_slices = bits.Bit();
  if (bits.Bit()) {
    parameters.has_deblocking_override = bits.Bit();
    parameters.has_no_deblocking = bits.Bit();
    if (!parameters.has_no_deblocking) {
      bits.Signed();
      bits.Signed();
    }
  }
  if (bits.Bit()) SkipScaling(bits);
  parameters.has_reordering = bits.Bit();
  bits.Unsigned();  // log2_parallel_merge_level_minus2
  parameters.has_header_extension = bits.Bit();
  if (bits.Bit() && !ReadParameterExtensions(bits, parameters)) {
    return std::nullopt;
  }
  if (!bits.ok()) return std::nullopt;
  return parameters;
}

// What follows the picture's order in the header of a slice that is in none
// that is an IDR one. Returns how many pictures it refers to (NumPicTotalCurr),
// and whether vectors come from other pictures.
struct References {
  uint32_t used = 0;
  bool has_temporal_motion = false;
};
std::optional<References> ReadReferences(Bits &bits,
                                         const H265Sequence &sequence) {
  References references;
  const std::vector<H265ReferenceSet> &sets = sequence.reference_sets;
  if (!bits.Bit()) {
    std::optional<H265ReferenceSet> own =
        ReadReferenceSet(bits, sets, /*is_of_slice=*/true);
    if (!own.has_value()) return std::nullopt;
    references.used = CountUsed(*own);
  } else {
    uint32_t number = bits.Bits(BitsFor(sets.size()));
    if (number >= sets.size()) return std::nullopt;
    references.used = CountUsed(sets[number]);
  }
  if (sequence.has_long_term) {
    size_t known = sequence.long_term.size();
    uint32_t of_sequence = known > 0 ? bits.Unsigned() : 0;
    uint32_t own = bits.Unsigned();
    if (of_sequence > kMostLongTerm || own > kMostLongTerm) return std::nullopt;
    for (uint32_t i = 0; i < of_sequence + own; ++i) {
      bool is_used = false;
      if (i < of_sequence) {
        uint32_t number = bits.Bits(BitsFor(known));
        if (number >= known) return std::nullopt;
        is_used = sequence.long_term[number];
      } else {
        bits.Bits(sequence.order_bits);
        is_used = bits.Bit();
      }
      references.used += is_used ? 1 : 0;
      if (bits.Bit()) bits.Unsigned();
    }
  }
  if (sequence.has_temporal_motion) references.has_temporal_motion = bits.Bit();
  return references;
}

// pred_weight_table (7.3.6.3)
void SkipWeights(Bits &bits, uint32_t references, bool has_chroma) {
  std::array<bool, kMostReferences> luma = {};
  std::array<bool, kMostReferences> chroma = {};
  for (uint32_t i = 0; i < references; ++i) luma[i] = bits.Bit();
  for (uint32_t i = 0; has_chroma && i < references; ++i) {
    chroma[i] = bits.Bit();
  }
  for (uint32_t i = 0; i < references; ++i) {
    uint32_t numbers = (luma[i] ? 2 : 0) + (chroma[i] ? 4 : 0);
    for (; numbers > 0; --numbers) bits.Signed();
  }
}

// PicOrderCntVal (8.3.1), after a picture of the order `last`.
int32_t OrderAfter(int32_t last, uint32_t low, uint32_t bits) {
  int32_t range = int32_t{1} << bits;
  int32_t last_low = last & (range - 1);
  int32_t high = last - last_low;
  auto now = static_cast<int32_t>(low);
  // Not beyond what the standard has, whatever the stream says.
  constexpr int32_t kMost = 1 << 30;
  if (now < last_low && last_low - now >= range / 2 && high < kMost) {
    high += range;
  } else if (now > last_low && now - last_low > range / 2 && high > -kMost) {
    high -= range;
  }
  return high + now;
}

// What a slice of P or B has between the offsets and its quantizer.
bool ReadMotionHeader(Bits &bits, const H265ParameterSets::Slice &slice,
                      const References &references, H265SliceHeader &header) {
  const H265Parameters &parameters = slice.parameters;
  bool is_b = header.type == H265SliceType::kB;
  size_t lists = is_b ? 2 : 1;
  bool has_own = bits.Bit();
  for (size_t list = 0; list < lists; ++list) {
    header.references[list] =
        has_own ? bits.Unsigned() + 1 : parameters.references[list];
    if (header.references[list] == 0 ||
        header.references[list] > kMostReferences) {
      return false;
    }
  }
  if (parameters.has_reordering && references.used > 1) {
    for (size_t list = 0; list < lists; ++list) {
      if (!bits.Bit()) continue;
      for (uint32_t i = 0; i < header.references[list]; ++i) {
        bits.Bits(BitsFor(references.used));
      }
    }
  }
  if (is_b) header.has_no_second_motion = bits.Bit();
  bool has_other_contexts = parameters.has_context_choice && bits.Bit();
  header.context_table = is_b != has_other_contexts ? 2 : 1;
  if (references.has_temporal_motion) {
    size_t list = is_b && !bits.Bit() ? 1 : 0;
    if (header.references[list] > 1) bits.Unsigned();
  }
  if (is_b ? parameters.weighs_b : parameters.weighs_p) {
    bool has_chroma = slice.sequence.planes_chroma() != 0;
    bits.Unsigned();
    if (has_chroma) bits.Signed();
    for (size_t list = 0; list < lists; ++list) {
      SkipWeights(bits, header.references[list], has_chroma);
    }
  }
  uint32_t fewer = bits.Unsigned();
  if (fewer > 4) return false;
  header.merge_candidates = 5 - fewer;
  return true;
}

// The part of the header that a dependent segment does not have.
bool ReadOwnHeader(Bits &bits, const H265UnitHeader &unit, int32_t last_order,
                   const H265ParameterSets::Slice &slice,
                   H265SliceHeader &header) {
  const H265Sequence &sequence = slice.sequence;
  const H265Parameters &parameters = slice.parameters;
  bits.Bits(parameters.extra_header_bits);
  uint32_t type = bits.Unsigned();
  if (type > 2) return false;
  header.type = static_cast<H265SliceType>(type);
  if (parameters.has_output_flag) bits.Bit();
  if (sequence.has_separate_planes) bits.Bits(2);
  References references;
  if (!unit.is_idr()) {
    uint32_t order = bits.Bits(sequence.order_bits);
    header.order = OrderAfter(last_order, order, sequence.order_bits);
    std::optional<References> read = ReadReferences(bits, sequence);
    if (!read.has_value()) return false;
    references = *read;
  }
  if (sequence.has_offsets) {
    header.has_luma_offsets = bits.Bit();
    if (sequence.planes_chroma() != 0) header.has_chroma_offsets = bits.Bit();
  }
  if (header.type != H265SliceType::kI &&
      !ReadMotionHeader(bits, slice, references, header)) {
    return false;
  }
  int32_t change = bits.Signed();
  header.quantizer = parameters.quantizer + change;
  int32_t least = -6 * static_cast<int32_t>(sequence.luma_bits - 8);
  if (change < -200 || change > 200 || header.quantizer < least ||
      header.quantizer > 51) {
    return false;
  }
  if (parameters.has_slice_chroma_quantizers) {
    bits.Signed();
    bits.Signed();
  }
  if (parameters.has_chroma_quantizers) {
    header.has_chroma_quantizers = bits.Bit();
  }
  bool has_no_deblocking = parameters.has_no_deblocking;
  if (parameters.has_deblocking_override && bits.Bit()) {
    has_no_deblocking = bits.Bit();
    if (!has_no_deblocking) {
      bits.Signed();
      bits.Signed();
    }
  }
  if (parameters.filters_across_slices &&
      (header.has_luma_offsets || header.has_chroma_offsets ||
       !has_no_deblocking)) {
    bits.Bit();
  }
  return true;
}

// What comes last in every header. False if the data does not begin after it.
bool ReadEnd(Bits &bits, const H265ParameterSets::Slice &slice,
             H265SliceHeader &header) {
  header.part_sizes = 0;
  if (slice.parameters.has_tiles || slice.parameters.has_wavefronts) {
    uint32_t count = bits.Unsigned();
    if (count > slice.sequence.tree_columns() * slice.sequence.tree_rows()) {
      return false;
    }
    if (count > 0) {
      uint32_t size = bits.Unsigned();
      if (size >= 32) return false;
      header.part_sizes = count;
      header.part_size_bits = size + 1;
      header.part_sizes_at = bits.position();
      for (uint32_t i = 0; i < count && bits.ok(); ++i) bits.Bits(size + 1);
    }
  }
  if (slice.parameters.has_header_extension) {
    uint32_t bytes = bits.Unsigned();
    if (bytes > 256) return false;
    Skip(bits, 8 * bytes);
  }
  if (!bits.Bit()) return false;
  while (bits.position() % 8 != 0) {
    if (bits.Bit()) return false;
  }
  return bits.ok();
}

}  // namespace

std::optional<H265UnitHeader> ReadH265UnitHeader(
    std::span<const uint8_t> unit) {
  if (unit.size() < H265UnitHeader::kSize) return std::nullopt;
  uint32_t bits = uint32_t{unit[0]} << 8 | unit[1];
  // forbidden_zero_bit, and a TemporalId of -1.
  if (bits >> 15 != 0 || (bits & 7) == 0) return std::nullopt;
  return H265UnitHeader{
      .type = bits >> 9, .layer = bits >> 3 & 63, .temporal = (bits & 7) - 1};
}

void H265ParameterSets::Read(uint32_t unit_type,
                             std::span<const uint8_t> payload) {
  if (unit_type == kH265SequenceSet) {
    std::optional<NumberedSequence> read = ReadNumberedSequence(payload);
    if (!read.has_value()) return;
    sequences_.erase(read->id);
    if (read->sequence.has_value()) {
      sequences_[read->id] = *std::move(read->sequence);
    }
  } else if (unit_type == kH265PictureSet) {
    Bits bits(payload);
    uint32_t id = bits.Unsigned();
    if (!bits.ok() || id >= kMostParameters) return;
    parameters_.erase(id);
    std::optional<H265Parameters> parameters = ReadParameters(bits);
    if (parameters.has_value()) parameters_[id] = *std::move(parameters);
  }
}

void H265ParameterSets::Take(const H265ParameterSets &other) {
  for (const auto &[id, sequence] : other.sequences_) {
    sequences_.insert_or_assign(id, sequence);
  }
  for (const auto &[id, parameters] : other.parameters_) {
    parameters_.insert_or_assign(id, parameters);
  }
}

std::optional<uint32_t> H265ParameterSets::IdOf(
    uint32_t unit_type, std::span<const uint8_t> payload) {
  if (unit_type == kH265SequenceSet) {
    std::optional<NumberedSequence> read = ReadNumberedSequence(payload);
    if (!read.has_value()) return std::nullopt;
    return read->id;
  }
  if (unit_type != kH265PictureSet) return std::nullopt;
  Bits bits(payload);
  uint32_t id = bits.Unsigned();
  if (!bits.ok() || id >= kMostParameters) return std::nullopt;
  return id;
}

void H265ParameterSets::Before::Show(const H265UnitHeader &unit,
                                     const Slice &slice) {
  last_ = slice;
  // Not after one that a decoder may leave out: RADL, RASL and those that no
  // other of their layer refers to (8.3.1).
  bool may_be_left_out = (unit.type >= 6 && unit.type <= 9) ||
                         (unit.type < 16 && unit.type % 2 == 0);
  if (unit.temporal == 0 && !may_be_left_out) order_ = slice.header.order;
}

std::optional<H265ParameterSets::Slice> H265ParameterSets::ReadSlice(
    const H265UnitHeader &unit, std::span<const uint8_t> payload,
    const Before &before) const {
  if (!unit.is_slice() || unit.layer != 0) return std::nullopt;
  Bits bits(payload);
  bool is_first = bits.Bit();
  if (unit.is_random_access()) bits.Bit();
  uint32_t id = bits.Unsigned();
  auto parameters = parameters_.find(id);
  if (!bits.ok() || parameters == parameters_.end()) return std::nullopt;
  auto sequence = sequences_.find(parameters->second.sequence);
  if (sequence == sequences_.end() || sequence->second.is_unknown ||
      parameters->second.is_unknown) {
    return std::nullopt;
  }
  uint32_t blocks =
      sequence->second.tree_columns() * sequence->second.tree_rows();
  bool is_dependent = false;
  uint32_t address = 0;
  if (!is_first) {
    is_dependent = parameters->second.has_dependent_slices && bits.Bit();
    address = bits.Bits(BitsFor(blocks));
    // The first block is that of the first segment.
    if (address == 0 || address >= blocks) return std::nullopt;
  }
  Slice slice = {.sequence = sequence->second,
                 .parameters = parameters->second,
                 .header = {}};
  if (is_dependent) {
    // The header has only what its sets let it have.
    if (!before.last_.has_value() || before.last_->header.picture_set != id ||
        before.last_->sequence != slice.sequence ||
        before.last_->parameters != slice.parameters) {
      return std::nullopt;
    }
    slice.header = before.last_->header;
  }
  H265SliceHeader &header = slice.header;
  header.picture_set = id;
  header.is_first = is_first;
  header.is_dependent = is_dependent;
  header.address = address;
  header.temporal = unit.temporal;
  if (!is_dependent) {
    header.slice_address = address;
    if (!ReadOwnHeader(bits, unit, before.order_, slice, header)) {
      return std::nullopt;
    }
  }
  if (!ReadEnd(bits, slice, header)) return std::nullopt;
  header.data = bits.position() / 8;
  return slice;
}

}  // namespace refold
