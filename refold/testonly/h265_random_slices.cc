// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h265_random_slices.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

#include "refold/h265_headers.h"
#include "refold/testonly/h265_payloads.h"

namespace refold {
namespace {

class Chooser {
 public:
  explicit Chooser(std::mt19937 &random) : random_(random) {}

  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  bool IsEven() { return Below(2) == 0; }

  void Choose(H265Sequence &sequence) {
    sequence.chroma = Below(4);
    sequence.has_separate_planes = sequence.chroma == 3 && Below(4) == 0;
    uint32_t coding = 3 + Below(4);
    sequence.smallest_coding = coding;
    sequence.tree = std::max(4U, coding + Below(7 - coding));
    uint32_t transform = 2 + Below(std::min(coding - 2, 4U));
    sequence.smallest_transform = transform;
    sequence.largest_transform =
        transform + Below(std::min(sequence.tree, 5U) - transform + 1);
    sequence.width = (1 + Below(12)) << coding;
    sequence.height = (1 + Below(12)) << coding;
    sequence.luma_bits = 8 + Below(9);
    sequence.chroma_bits = 8 + Below(9);
    sequence.order_bits = 4 + Below(13);
    sequence.motion_depth = Below(5);
    sequence.intra_depth = Below(5);
    sequence.has_unequal_halves = IsEven();
    sequence.has_offsets = IsEven();
    sequence.has_samples = IsEven();
    if (sequence.has_samples) {
      sequence.luma_sample_bits = 1 + Below(16);
      sequence.chroma_sample_bits = 1 + Below(16);
      sequence.smallest_samples = 3 + Below(3);
      sequence.largest_samples =
          sequence.smallest_samples + Below(6 - sequence.smallest_samples);
    }
    for (uint32_t sets = Below(10); sets > 0; --sets) {
      sequence.reference_sets.push_back(ReferenceSet());
    }
    sequence.has_long_term = IsEven();
    if (sequence.has_long_term) {
      for (uint32_t count = Below(4); count > 0; --count) {
        sequence.long_term.push_back(IsEven());
      }
    }
    sequence.has_temporal_motion = IsEven();
  }

  H265ReferenceSet ReferenceSet() {
    H265ReferenceSet set;
    for (int32_t sign : {-1, 1}) {
      int32_t distance = 0;
      for (uint32_t count = Below(4); count > 0; --count) {
        distance += sign * static_cast<int32_t>(1 + Below(5));
        (sign < 0 ? set.before : set.after)
            .push_back({.distance = distance, .is_used = IsEven()});
      }
    }
    return set;
  }

  void Choose(const H265Sequence &sequence, H265Parameters &parameters) {
    parameters.has_output_flag = IsEven();
    parameters.extra_header_bits = Below(8);
    parameters.hides_signs = IsEven();
    parameters.has_context_choice = IsEven();
    parameters.references = {1 + Below(15), 1 + Below(15)};
    parameters.quantizer = static_cast<int32_t>(Below(52));
    parameters.may_skip_transform = IsEven();
    if (parameters.may_skip_transform) {
      parameters.largest_skipped_transform = 2 + Below(4);
    }
    parameters.has_quantizer_changes = IsEven();
    if (parameters.has_quantizer_changes) {
      parameters.quantizer_depth = Below(4);
    }
    parameters.has_slice_chroma_quantizers = IsEven();
    parameters.weighs_p = IsEven();
    parameters.weighs_b = IsEven();
    parameters.may_be_lossless = IsEven();
    parameters.has_wavefronts = IsEven();
    parameters.has_tiles = IsEven();
    if (parameters.has_tiles) ChooseTiles(sequence, parameters);
    parameters.filters_across_slices = IsEven();
    parameters.has_deblocking_override = IsEven();
    parameters.has_no_deblocking = IsEven();
    parameters.has_reordering = IsEven();
    parameters.has_header_extension = IsEven();
    parameters.has_chroma_quantizers = IsEven();
    if (parameters.has_chroma_quantizers) {
      parameters.chroma_quantizer_depth = Below(4);
      parameters.chroma_quantizers = 1 + Below(6);
    }
  }

  void Choose(const H265Sequence &sequence, const H265Parameters &parameters,
              H265SliceHeader &header) {
    header.is_first = true;
    header.type = std::array{H265SliceType::kI, H265SliceType::kP,
                             H265SliceType::kB}[Below(3)];
    header.has_luma_offsets = sequence.has_offsets && IsEven();
    header.has_chroma_offsets =
        sequence.has_offsets && sequence.planes_chroma() != 0 && IsEven();
    header.quantizer = static_cast<int32_t>(Below(52));
    header.has_chroma_quantizers = parameters.has_chroma_quantizers && IsEven();
    if (header.type == H265SliceType::kI) return;
    bool is_b = header.type == H265SliceType::kB;
    header.references = {1 + Below(16), is_b ? 1 + Below(16) : 0};
    header.has_no_second_motion = is_b && IsEven();
    bool is_other = parameters.has_context_choice && IsEven();
    header.context_table = is_b != is_other ? 2 : 1;
    header.merge_candidates = 1 + Below(5);
  }

 private:
  // The sizes of `count` parts of `all` but the last.
  std::vector<uint32_t> Parts(uint32_t all, uint32_t count) {
    std::vector<uint32_t> sizes;
    uint32_t left = all;
    for (uint32_t i = count - 1; i > 0; --i) {
      sizes.push_back(1 + Below(left - i));
      left -= sizes.back();
    }
    return sizes;
  }

  void ChooseTiles(const H265Sequence &sequence, H265Parameters &parameters) {
    uint32_t columns = sequence.tree_columns();
    uint32_t rows = sequence.tree_rows();
    parameters.tile_columns = 1 + Below(std::min(4U, columns));
    parameters.tile_rows = 1 + Below(std::min(4U, rows));
    parameters.has_equal_tiles = IsEven();
    if (parameters.has_equal_tiles) return;
    parameters.column_widths = Parts(columns, parameters.tile_columns);
    parameters.row_heights = Parts(rows, parameters.tile_rows);
  }

  std::mt19937 &random_;
};

uint32_t CountUsed(const H265ReferenceSet &set) {
  uint32_t used = 0;
  for (const auto *pictures : {&set.before, &set.after}) {
    for (const H265ReferenceSet::Picture &one : *pictures) {
      if (one.is_used) ++used;
    }
  }
  return used;
}

}  // namespace

H265ParameterSets::Slice H265AnySlice(std::mt19937 &random) {
  Chooser chooser(random);
  H265ParameterSets::Slice slice;
  chooser.Choose(slice.sequence);
  chooser.Choose(slice.sequence, slice.parameters);
  chooser.Choose(slice.sequence, slice.parameters, slice.header);
  return slice;
}

H265SlicePlace H265AnyPlace(const H265ParameterSets::Slice &slice,
                            std::mt19937 &random) {
  Chooser chooser(random);
  const H265Sequence &sequence = slice.sequence;
  H265SlicePlace place;
  place.unit_type =
      std::array{1U, 0U, 5U, 9U, 16U, 19U, 20U, 21U}[chooser.Below(8)];
  if (place.unit_type == 19 || place.unit_type == 20) return place;
  place.order = chooser.Below(1U << sequence.order_bits);
  auto sets = static_cast<uint32_t>(sequence.reference_sets.size());
  if (sets == 0 || chooser.IsEven()) {
    place.own_set = chooser.ReferenceSet();
    place.used = CountUsed(*place.own_set);
  } else {
    place.reference_set = chooser.Below(sets);
    place.used = CountUsed(sequence.reference_sets[place.reference_set]);
  }
  if (sequence.has_long_term) {
    for (uint32_t count = chooser.Below(4); count > 0; --count) {
      place.long_term.push_back(chooser.Below(1U << sequence.order_bits));
      ++place.used;
    }
    auto known = static_cast<uint32_t>(sequence.long_term.size());
    for (uint32_t count = known == 0 ? 0 : chooser.Below(4); count > 0;
         --count) {
      place.known_long_term.push_back(chooser.Below(known));
      if (sequence.long_term[place.known_long_term.back()]) ++place.used;
    }
  }
  place.has_motion_of_second = chooser.IsEven();
  return place;
}

}  // namespace refold
