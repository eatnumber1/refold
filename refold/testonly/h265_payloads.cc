// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h265_payloads.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_nal.h"
#include "refold/h265_headers.h"
#include "refold/testonly/h264_payloads.h"

namespace refold {
namespace {

using Bits = H264PayloadBits;

// profile_tier_level (7.3.3), of the extensions for other depths and kinds of
// chroma.
void AddProfile(uint32_t layers, Bits &out) {
  out.Bits(4, 8).Bits(1U << (31 - 4), 32);
  out.Bits(9, 4).Bits(0, 32).Bits(0, 12).Bits(120, 8);
  for (uint32_t i = 0; i < layers; ++i) out.Bit(i % 2 == 0).Bit(true);
  if (layers > 0) out.Bits(0, 2 * (8 - layers));
  for (uint32_t i = 0; i < layers; ++i) {
    if (i % 2 == 0)
      out.Bits(4, 8)
          .Bits(1U << (31 - 4), 32)
          .Bits(9, 4)
          .Bits(0, 32)
          .Bits(0, 12);
    out.Bits(90, 8);
  }
}

void AddReferenceSet(const H265ReferenceSet &set, Bits &out) {
  out.Unsigned(static_cast<uint32_t>(set.before.size()));
  out.Unsigned(static_cast<uint32_t>(set.after.size()));
  for (const auto *pictures : {&set.before, &set.after}) {
    int32_t last = 0;
    int32_t sign = pictures == &set.before ? -1 : 1;
    for (const H265ReferenceSet::Picture &one : *pictures) {
      out.Unsigned(static_cast<uint32_t>(sign * (one.distance - last) - 1));
      out.Bit(one.is_used);
      last = one.distance;
    }
  }
}

// scaling_list_data (7.3.4), with each way to say a list.
void AddScaling(Bits &out) {
  for (uint32_t size = 0; size < 4; ++size) {
    for (uint32_t matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
      if (matrix % 2 == 0) {
        out.Bit(false).Unsigned(0);
        continue;
      }
      out.Bit(true);
      if (size > 1) out.Signed(3);
      for (uint32_t i = 0; i < (size == 0 ? 16U : 64U); ++i) {
        out.Signed(i % 2 == 0 ? 1 : -1);
      }
    }
  }
}

// vui_parameters and hrd_parameters (E.2), with all that they may have.
void AddUsability(uint32_t layers, Bits &out) {
  out.Bit(true).Bits(255, 8).Bits(4, 16).Bits(3, 16);
  out.Bit(true).Bit(false);
  out.Bit(true).Bits(5, 3).Bit(false).Bit(true).Bits(0x010101, 24);
  out.Bit(true).Unsigned(1).Unsigned(1);
  out.Bits(0, 3);
  out.Bit(true).Unsigned(0).Unsigned(1).Unsigned(2).Unsigned(3);
  out.Bit(true).Bits(1, 32).Bits(25, 32).Bit(true).Unsigned(7);
  out.Bit(true);
  // The buffers of units and of the stream, by parts of pictures too.
  out.Bit(true).Bit(true).Bit(true).Bits(3, 19).Bits(0x21, 8).Bits(2, 4);
  out.Bits(77, 15);
  for (uint32_t i = 0; i <= layers; ++i) {
    // Whether pictures come at a fixed rate: in general, in the stream, or not.
    uint32_t count = 1;
    if (i % 3 == 0) {
      out.Bit(true).Unsigned(4);
    } else if (i % 3 == 1) {
      out.Bit(false).Bit(true).Unsigned(4);
    } else {
      out.Bit(false).Bit(false).Bit(true);
    }
    if (i % 3 != 2) out.Unsigned((count = 2) - 1);
    for (uint32_t j = 0; j < 2 * count; ++j) {
      out.Unsigned(5).Unsigned(6).Unsigned(7).Unsigned(8).Bit(false);
    }
  }
  out.Bit(true).Bits(3, 3);
  for (uint32_t i = 0; i < 5; ++i) out.Unsigned(i);
}

// Ceil(Log2(count))
uint32_t BitsFor(uint32_t count) {
  return count <= 1 ? 0U : static_cast<uint32_t>(std::bit_width(count - 1));
}

bool IsIdr(const H265SlicePlace &place) {
  return place.unit_type == 19 || place.unit_type == 20;
}

void AddWeights(const H265ParameterSets::Slice &slice, Bits &out) {
  bool has_chroma = slice.sequence.planes_chroma() != 0;
  out.Unsigned(5);
  if (has_chroma) out.Signed(-1);
  size_t lists = slice.header.type == H265SliceType::kB ? 2 : 1;
  for (size_t list = 0; list < lists; ++list) {
    uint32_t count = slice.header.references[list];
    for (uint32_t i = 0; i < count; ++i) out.Bit(i % 2 == 0);
    for (uint32_t i = 0; has_chroma && i < count; ++i) out.Bit(i % 3 == 0);
    for (uint32_t i = 0; i < count; ++i) {
      if (i % 2 == 0) out.Signed(1).Signed(-2);
      if (has_chroma && i % 3 == 0)
        out.Signed(1).Signed(-3).Signed(2).Signed(3);
    }
  }
}

void AddReferences(const H265ParameterSets::Slice &slice,
                   const H265SlicePlace &place, Bits &out) {
  const H265Sequence &sequence = slice.sequence;
  auto sets = static_cast<uint32_t>(sequence.reference_sets.size());
  out.Bits(place.order & ((1U << sequence.order_bits) - 1),
           sequence.order_bits);
  if (place.goes_on_from_last) {
    const H265ReferenceSet &last = sequence.reference_sets.back();
    out.Bit(false).Bit(true).Unsigned(0).Bit(true).Unsigned(0);
    for (size_t i = 0; i <= last.before.size() + last.after.size(); ++i) {
      out.Bit(true);
    }
  } else if (place.own_set.has_value()) {
    out.Bit(false);
    if (sets > 0) out.Bit(false);
    AddReferenceSet(*place.own_set, out);
  } else {
    out.Bit(true).Bits(place.reference_set, BitsFor(sets));
  }
  if (sequence.has_long_term) {
    if (!sequence.long_term.empty()) {
      out.Unsigned(static_cast<uint32_t>(place.known_long_term.size()));
    }
    out.Unsigned(static_cast<uint32_t>(place.long_term.size()));
    // Each with the high bits of its order.
    for (uint32_t number : place.known_long_term) {
      auto known = static_cast<uint32_t>(sequence.long_term.size());
      out.Bits(number, BitsFor(known)).Bit(true).Unsigned(3);
    }
    for (uint32_t order : place.long_term) {
      out.Bits(order, sequence.order_bits).Bit(true).Bit(false);
    }
  }
  if (sequence.has_temporal_motion) out.Bit(true);
}

void AddMotionHeader(const H265ParameterSets::Slice &slice,
                     const H265SlicePlace &place, Bits &out) {
  const H265SliceHeader &header = slice.header;
  bool is_b = header.type == H265SliceType::kB;
  size_t lists = is_b ? 2 : 1;
  out.Bit(true);
  for (size_t list = 0; list < lists; ++list) {
    out.Unsigned(header.references[list] - 1);
  }
  if (slice.parameters.has_reordering && place.used > 1) {
    for (size_t list = 0; list < lists; ++list) {
      out.Bit(list == 0);
      if (list != 0) continue;
      for (uint32_t i = 0; i < header.references[list]; ++i) {
        out.Bits(i % place.used, BitsFor(place.used));
      }
    }
  }
  if (is_b) out.Bit(header.has_no_second_motion);
  if (slice.parameters.has_context_choice) {
    out.Bit(header.context_table != (is_b ? 2 : 1));
  }
  if (slice.sequence.has_temporal_motion && !IsIdr(place)) {
    if (is_b) out.Bit(!place.has_motion_of_second);
    size_t list = is_b && place.has_motion_of_second ? 1 : 0;
    if (header.references[list] > 1) out.Unsigned(1);
  }
  if (is_b ? slice.parameters.weighs_b : slice.parameters.weighs_p) {
    AddWeights(slice, out);
  }
  out.Unsigned(5 - header.merge_candidates);
}

void AddOwnHeader(const H265ParameterSets::Slice &slice,
                  const H265SlicePlace &place, Bits &out) {
  const H265Sequence &sequence = slice.sequence;
  const H265Parameters &parameters = slice.parameters;
  const H265SliceHeader &header = slice.header;
  out.Bits(0, parameters.extra_header_bits);
  out.Unsigned(static_cast<uint32_t>(header.type));
  if (parameters.has_output_flag) out.Bit(true);
  if (sequence.has_separate_planes) out.Bits(0, 2);
  if (!IsIdr(place)) AddReferences(slice, place, out);
  if (sequence.has_offsets) {
    out.Bit(header.has_luma_offsets);
    if (sequence.planes_chroma() != 0) out.Bit(header.has_chroma_offsets);
  }
  if (header.type != H265SliceType::kI) AddMotionHeader(slice, place, out);
  out.Signed(header.quantizer - parameters.quantizer);
  if (parameters.has_slice_chroma_quantizers) out.Signed(2).Signed(-1);
  if (parameters.has_chroma_quantizers) out.Bit(header.has_chroma_quantizers);
  if (parameters.has_deblocking_override) {
    out.Bit(true).Bit(false).Signed(1).Signed(-1);
  }
  bool has_deblocking =
      parameters.has_deblocking_override || !parameters.has_no_deblocking;
  if (parameters.filters_across_slices &&
      (header.has_luma_offsets || header.has_chroma_offsets ||
       has_deblocking)) {
    out.Bit(false);
  }
}

}  // namespace

std::vector<uint8_t> H265VideoPayload() {
  Bits out;
  out.Bits(0, 4).Bits(3, 2).Bits(0, 6).Bits(0, 3).Bit(true).Bits(0xFFFF, 16);
  AddProfile(0, out);
  out.Bit(true).Unsigned(4).Unsigned(0).Unsigned(0);
  out.Bits(0, 6).Unsigned(0).Bit(false).Bit(false);
  return out.Payload();
}

std::vector<uint8_t> H265SequencePayload(const H265Sequence &sequence,
                                         uint32_t id,
                                         const H265Extras &extras) {
  Bits out;
  out.Bits(0, 4).Bits(extras.layers, 3).Bit(true);
  AddProfile(extras.layers, out);
  out.Unsigned(id).Unsigned(sequence.chroma);
  if (sequence.chroma == 3) out.Bit(sequence.has_separate_planes);
  out.Unsigned(sequence.width).Unsigned(sequence.height);
  out.Bit(extras.has_all);
  if (extras.has_all) out.Unsigned(0).Unsigned(1).Unsigned(0).Unsigned(2);
  out.Unsigned(sequence.luma_bits - 8).Unsigned(sequence.chroma_bits - 8);
  out.Unsigned(sequence.order_bits - 4).Bit(extras.has_all);
  for (uint32_t i = extras.has_all ? 0 : extras.layers; i <= extras.layers;
       ++i) {
    out.Unsigned(4).Unsigned(0).Unsigned(0);
  }
  out.Unsigned(sequence.smallest_coding - 3);
  out.Unsigned(sequence.tree - sequence.smallest_coding);
  out.Unsigned(sequence.smallest_transform - 2);
  out.Unsigned(sequence.largest_transform - sequence.smallest_transform);
  out.Unsigned(sequence.motion_depth).Unsigned(sequence.intra_depth);
  out.Bit(extras.has_all);
  if (extras.has_all) AddScaling(out.Bit(true));
  out.Bit(sequence.has_unequal_halves).Bit(sequence.has_offsets);
  out.Bit(sequence.has_samples);
  if (sequence.has_samples) {
    out.Bits(sequence.luma_sample_bits - 1, 4);
    out.Bits(sequence.chroma_sample_bits - 1, 4);
    out.Unsigned(sequence.smallest_samples - 3);
    out.Unsigned(sequence.largest_samples - sequence.smallest_samples);
    // Nothing is smoothed there.
    out.Bit(true);
  }
  out.Unsigned(static_cast<uint32_t>(sequence.reference_sets.size()));
  for (size_t i = 0; i < sequence.reference_sets.size(); ++i) {
    if (i > 0) out.Bit(false);
    AddReferenceSet(sequence.reference_sets[i], out);
  }
  out.Bit(sequence.has_long_term);
  if (sequence.has_long_term) {
    out.Unsigned(static_cast<uint32_t>(sequence.long_term.size()));
    for (bool is_used : sequence.long_term) {
      out.Bits(0, sequence.order_bits).Bit(is_used);
    }
  }
  out.Bit(sequence.has_temporal_motion).Bit(true).Bit(extras.has_all);
  if (extras.has_all) AddUsability(extras.layers, out);
  // An extension that changes what is coded: extended_precision_processing.
  out.Bit(sequence.is_unknown);
  if (sequence.is_unknown) out.Bit(true).Bits(0, 7).Bits(1U << 4, 9);
  return out.Payload();
}

std::vector<uint8_t> H265ParametersPayload(const H265Parameters &parameters,
                                           uint32_t id,
                                           const H265Extras &extras) {
  Bits out;
  out.Unsigned(id).Unsigned(parameters.sequence);
  out.Bit(parameters.has_dependent_slices).Bit(parameters.has_output_flag);
  out.Bits(parameters.extra_header_bits, 3).Bit(parameters.hides_signs);
  out.Bit(parameters.has_context_choice);
  for (uint32_t count : parameters.references) out.Unsigned(count - 1);
  out.Signed(parameters.quantizer - 26).Bit(false);
  out.Bit(parameters.may_skip_transform).Bit(parameters.has_quantizer_changes);
  if (parameters.has_quantizer_changes) {
    out.Unsigned(parameters.quantizer_depth);
  }
  out.Signed(-3).Signed(4).Bit(parameters.has_slice_chroma_quantizers);
  out.Bit(parameters.weighs_p).Bit(parameters.weighs_b);
  out.Bit(parameters.may_be_lossless).Bit(parameters.has_tiles);
  out.Bit(parameters.has_wavefronts);
  if (parameters.has_tiles) {
    out.Unsigned(parameters.tile_columns - 1);
    out.Unsigned(parameters.tile_rows - 1).Bit(parameters.has_equal_tiles);
    for (uint32_t width : parameters.column_widths) out.Unsigned(width - 1);
    for (uint32_t height : parameters.row_heights) out.Unsigned(height - 1);
    out.Bit(true);
  }
  out.Bit(parameters.filters_across_slices);
  bool has_control =
      parameters.has_deblocking_override || parameters.has_no_deblocking;
  out.Bit(has_control);
  if (has_control) {
    out.Bit(parameters.has_deblocking_override);
    out.Bit(parameters.has_no_deblocking);
    if (!parameters.has_no_deblocking) out.Signed(-2).Signed(3);
  }
  out.Bit(extras.has_all);
  if (extras.has_all) AddScaling(out);
  out.Bit(parameters.has_reordering).Unsigned(0);
  out.Bit(parameters.has_header_extension);
  bool has_range = parameters.has_chroma_quantizers ||
                   parameters.largest_skipped_transform > 2 ||
                   parameters.is_unknown;
  out.Bit(has_range);
  if (has_range) {
    out.Bit(true).Bits(0, 7);
    if (parameters.may_skip_transform) {
      out.Unsigned(parameters.largest_skipped_transform - 2);
    }
    // cross_component_prediction_enabled_flag
    out.Bit(parameters.is_unknown).Bit(parameters.has_chroma_quantizers);
    if (parameters.has_chroma_quantizers) {
      out.Unsigned(parameters.chroma_quantizer_depth);
      out.Unsigned(parameters.chroma_quantizers - 1);
      for (uint32_t i = 0; i < parameters.chroma_quantizers; ++i) {
        out.Signed(static_cast<int32_t>(i)).Signed(-2);
      }
    }
    out.Unsigned(0).Unsigned(0);
  }
  return out.Payload();
}

std::vector<uint8_t> H265SliceBeginningOf(const H265ParameterSets::Slice &slice,
                                          const H265SlicePlace &place) {
  const H265SliceHeader &header = slice.header;
  Bits out;
  out.Bit(header.is_first);
  if (place.unit_type >= 16 && place.unit_type <= 23) out.Bit(false);
  out.Unsigned(header.picture_set);
  if (!header.is_first) {
    if (slice.parameters.has_dependent_slices) out.Bit(header.is_dependent);
    out.Bits(header.address, BitsFor(slice.sequence.tree_columns() *
                                     slice.sequence.tree_rows()));
  }
  if (!header.is_dependent) AddOwnHeader(slice, place, out);
  if (slice.parameters.has_tiles || slice.parameters.has_wavefronts) {
    out.Unsigned(header.part_sizes);
    if (header.part_sizes > 0) out.Unsigned(header.part_size_bits - 1);
    // RefusesWhatTheWalkDoesNotKnow also writes an invalid 33-bit field.
    for (uint64_t bit = 0;
         bit < uint64_t{header.part_sizes} * header.part_size_bits; ++bit) {
      out.Bit(false);
    }
  }
  if (slice.parameters.has_header_extension) out.Unsigned(2).Bits(0xABCD, 16);
  return out.Payload();
}

std::vector<uint8_t> H265Unit(uint32_t type, std::span<const uint8_t> payload) {
  std::vector<uint8_t> unit = EscapeNal(payload);
  unit.insert(unit.begin(), {static_cast<uint8_t>(type << 1), uint8_t{1}});
  return unit;
}

}  // namespace refold
