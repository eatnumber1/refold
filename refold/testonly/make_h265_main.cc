// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes an H.265 stream that no encoder would make: make_h265 KIND OUT, where
// KIND is one of those in KindOf. The same bytes each time.
//
// Its blocks are random (refold/testonly/h265_random_elements.h), and so is
// much of what its headers say. It holds to what the standard asks of a stream,
// so that each decoder must read the same elements from it.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/absl_check.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/testonly/h265_payloads.h"
#include "refold/testonly/h265_random_elements.h"

namespace refold {
namespace {

constexpr uint32_t kPictures = 16;

struct Kind {
  H265Sequence sequence;
  H265Parameters parameters;
};

H265ReferenceSet Before(std::vector<H265ReferenceSet::Picture> pictures) {
  return {.before = std::move(pictures), .after = {}};
}

std::optional<Kind> KindOf(std::string_view name) {
  Kind kind;
  H265Sequence &sequence = kind.sequence;
  H265Parameters &parameters = kind.parameters;
  // Neither side is a whole number of trees.
  sequence.width = 104;
  sequence.height = 72;
  sequence.order_bits = 6;
  sequence.largest_transform = 4;
  sequence.motion_depth = 1;
  sequence.intra_depth = 1;
  sequence.has_unequal_halves = true;
  sequence.has_offsets = true;
  sequence.has_samples = true;
  sequence.largest_samples = 4;
  sequence.has_temporal_motion = true;
  sequence.reference_sets = {Before({{.distance = -1, .is_used = true}}),
                             Before({{.distance = -1, .is_used = true},
                                     {.distance = -2, .is_used = true}}),
                             Before({{.distance = -1, .is_used = true}})};
  parameters.has_quantizer_changes = true;
  parameters.quantizer_depth = 1;
  parameters.may_skip_transform = true;
  parameters.may_be_lossless = true;
  if (name == "plain") {
    sequence.tree = 5;
    sequence.largest_transform = 5;
    sequence.has_long_term = true;
    parameters.hides_signs = true;
    parameters.has_context_choice = true;
    parameters.has_reordering = true;
    parameters.weighs_p = true;
    parameters.weighs_b = true;
    parameters.has_slice_chroma_quantizers = true;
    parameters.has_deblocking_override = true;
    parameters.filters_across_slices = true;
    parameters.extra_header_bits = 2;
    parameters.has_output_flag = true;
    return kind;
  }
  if (name == "tiles") {
    sequence.motion_depth = 0;
    sequence.intra_depth = 0;
    parameters.has_dependent_slices = true;
    parameters.has_tiles = true;
    parameters.tile_columns = 3;
    parameters.tile_rows = 2;
    parameters.has_equal_tiles = false;
    parameters.column_widths = {2, 1};
    parameters.row_heights = {3};
    parameters.has_header_extension = true;
    return kind;
  }
  if (name == "wavefronts") {
    parameters.has_dependent_slices = true;
    parameters.has_wavefronts = true;
    parameters.quantizer_depth = 0;
    sequence.has_unequal_halves = false;
    return kind;
  }
  if (name == "wide") {
    sequence.chroma = 2;
    sequence.luma_bits = 10;
    sequence.chroma_bits = 10;
    sequence.luma_sample_bits = 7;
    sequence.chroma_sample_bits = 9;
    sequence.tree = 6;
    sequence.largest_transform = 5;
    sequence.largest_samples = 5;
    parameters.has_chroma_quantizers = true;
    parameters.chroma_quantizer_depth = 2;
    // FFmpeg takes any smaller count for this.
    parameters.chroma_quantizers = 6;
    return kind;
  }
  if (name == "full") {
    sequence.chroma = 3;
    sequence.luma_bits = 12;
    sequence.chroma_bits = 12;
    sequence.luma_sample_bits = 12;
    sequence.chroma_sample_bits = 12;
    sequence.smallest_coding = 4;
    sequence.width = 112;
    sequence.height = 80;
    sequence.tree = 5;
    sequence.largest_transform = 5;
    sequence.smallest_samples = 4;
    sequence.largest_samples = 5;
    parameters.largest_skipped_transform = 4;
    parameters.has_chroma_quantizers = true;
    parameters.chroma_quantizers = 1;
    return kind;
  }
  return std::nullopt;
}

class Maker {
 public:
  explicit Maker(Kind kind) {
    slice_.sequence = std::move(kind.sequence);
    slice_.parameters = std::move(kind.parameters);
  }

  std::vector<uint8_t> Make() {
    Append(32, H265VideoPayload());
    Append(kH265SequenceSet, H265SequencePayload(slice_.sequence));
    Append(kH265PictureSet, H265ParametersPayload(slice_.parameters));
    for (uint32_t i = 0; i < kPictures; ++i) AddPicture(i);
    return std::move(stream_);
  }

 private:
  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }

  void Append(uint32_t type, const std::vector<uint8_t> &payload) {
    stream_.insert(stream_.end(), {0, 0, 0, 1});
    std::vector<uint8_t> unit = H265Unit(type, payload);
    stream_.insert(stream_.end(), unit.begin(), unit.end());
  }

  bool BeginsTile(uint32_t place) const {
    return place == 0 || picture_.TileOf(picture_.TreeAt(place - 1)) !=
                             picture_.TileOf(picture_.TreeAt(place));
  }
  // Whether a part of the data of its own begins there.
  bool BeginsPart(uint32_t place) const {
    if (BeginsTile(place)) return true;
    uint32_t tree = picture_.TreeAt(place);
    return slice_.parameters.has_wavefronts &&
           (tree % picture_.columns() == 0 ||
            picture_.TileOf(tree - 1) != picture_.TileOf(tree));
  }

  // Where the segment that begins at `place` ends. With tiles it has whole
  // ones, or is in one. With wavefronts it ends in the row that it begins in,
  // unless that is at its start (7.4.7.1).
  uint32_t EndOf(uint32_t place, bool has_whole_tiles) {
    uint32_t end =
        std::min(place + 1 + Below(picture_.trees() / 3), picture_.trees());
    if (slice_.parameters.has_tiles) {
      if (has_whole_tiles) {
        while (end < picture_.trees() && !BeginsTile(end)) ++end;
        return end;
      }
      for (uint32_t i = place + 1; i < end; ++i) {
        if (BeginsTile(i)) return i;
      }
    }
    if (slice_.parameters.has_wavefronts && !BeginsPart(place)) {
      for (uint32_t i = place + 1; i < end; ++i) {
        if (BeginsPart(i)) return i;
      }
    }
    return end;
  }

  void ChooseReferences(uint32_t order, H265SlicePlace &place) {
    place.used = std::min(order, 1 + Below(2));
    // The first picture stays for good, as one for a long time once it is in no
    // set.
    if (slice_.sequence.has_long_term && order == 2) place.used = 2;
    place.reference_set = place.used - 1;
    if (Below(3) == 0) {
      place.own_set = slice_.sequence.reference_sets[place.reference_set];
    } else if (place.used == 2 && Below(2) == 0) {
      place.goes_on_from_last = true;
    }
    if (slice_.sequence.has_long_term && order > 2) {
      place.long_term = {0};
      ++place.used;
    }
  }

  void ChooseHeader(const H265SlicePlace &place) {
    H265SliceHeader &header = slice_.header;
    header.type = place.used == 0 || Below(8) == 0 ? H265SliceType::kI
                  : Below(3) == 0                  ? H265SliceType::kP
                                                   : H265SliceType::kB;
    header.references = {1 + Below(3), 1 + Below(3)};
    header.has_no_second_motion = Below(2) == 0;
    bool is_b = header.type == H265SliceType::kB;
    bool is_other = slice_.parameters.has_context_choice && Below(2) == 0;
    header.context_table = header.type == H265SliceType::kI ? 0
                           : is_b != is_other               ? 2
                                                            : 1;
    header.merge_candidates = 1 + Below(5);
    header.quantizer = 10 + static_cast<int32_t>(Below(35));
    header.has_luma_offsets = Below(3) != 0;
    header.has_chroma_offsets =
        slice_.sequence.planes_chroma() != 0 && Below(3) != 0;
    header.has_chroma_quantizers = slice_.parameters.has_chroma_quantizers;
  }

  void AddPicture(uint32_t order) {
    H265SlicePlace place = {.unit_type = order == 0 ? 19U : 1U, .order = order};
    H265SliceHeader &header = slice_.header;
    header.address = 0;
    picture_.Begin(slice_);
    H265Picture walked;
    walked.Begin(slice_);
    H265KeptContexts kept;
    if (order > 0) ChooseReferences(order, place);
    bool has_whole_tiles = Below(2) == 0;
    // Whether the slice has to end with the part that it begins in.
    bool is_bound = false;
    uint32_t begin = 0;
    while (begin < picture_.trees()) {
      uint32_t end = EndOf(begin, has_whole_tiles);
      header.is_first = begin == 0;
      header.address = picture_.TreeAt(begin);
      header.is_dependent = slice_.parameters.has_dependent_slices &&
                            begin > 0 && !(is_bound && BeginsPart(begin)) &&
                            Below(2) == 0;
      if (!header.is_dependent) {
        // A slice as a whole holds to what EndOf says of its segments.
        is_bound =
            slice_.parameters.has_tiles ? !has_whole_tiles : !BeginsPart(begin);
        header.slice_address = header.address;
        ChooseHeader(place);
      }
      header.part_sizes = 0;
      header.part_size_bits = 20;
      for (uint32_t i = begin + 1; i < end; ++i) {
        if (BeginsPart(i)) ++header.part_sizes;
      }
      AddSegment(place, end - begin, walked, kept);
      begin = end;
    }
  }

  void AddSegment(const H265SlicePlace &place, uint32_t trees,
                  H265Picture &walked, H265KeptContexts &kept) {
    std::vector<uint8_t> payload = H265SliceBeginningOf(slice_, place);
    // Where the header has the sizes of the parts, as its readers find it.
    H265ParameterSets sets;
    sets.Read(kH265SequenceSet, H265SequencePayload(slice_.sequence));
    sets.Read(kH265PictureSet, H265ParametersPayload(slice_.parameters));
    H265UnitHeader unit = {.type = place.unit_type};
    std::optional<H265ParameterSets::Slice> read =
        sets.ReadSlice(unit, payload, before_);
    ABSL_CHECK(read.has_value());
    ABSL_CHECK(read->sequence == slice_.sequence);
    ABSL_CHECK(read->parameters == slice_.parameters);
    before_.Show(unit, *read);
    H265RandomElements in(slice_, trees, /*are_wild=*/false, random_);
    H264BitsOut bits(payload);
    H265Syntax out(bits, kept, slice_.header);
    ABSL_CHECK(H265Walk(slice_, walked, in, out).Run());
    FillPartSizes(read->header, out.parts(), payload);
    Append(place.unit_type, payload);
  }

  H265ParameterSets::Slice slice_;
  std::mt19937 random_{20261228};
  std::vector<uint8_t> stream_;
  // Knows the order of the trees.
  H265Picture picture_;
  H265ParameterSets::Before before_;
};

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  std::optional<refold::Kind> kind;
  if (arguments.size() == 3) kind = refold::KindOf(arguments[1]);
  if (!kind.has_value()) {
    absl::FPrintF(stderr, "usage: make_h265 KIND OUT\n");
    return 2;
  }
  std::vector<uint8_t> stream = refold::Maker(*std::move(kind)).Make();
  absl::Status status = bedrock::WriteStringToFile(
      std::string(arguments[2]), std::string(stream.begin(), stream.end()));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_h265: %s\n", status.ToString());
  return 1;
}
