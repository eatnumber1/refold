// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the walk over a slice's blocks (refold/h265_slice.h) needs of the
// parameter sets and of the slice's own header (ITU-T H.265, 7.3.2.2, 7.3.2.3
// and 7.3.6).
//
// The bytes of these are kept as they are, and both who takes a stream apart
// and who makes it again read them here. So a mistake in them costs space, or a
// stream that is not taken apart, and never data.
#ifndef REFOLD_H265_HEADERS_H_
#define REFOLD_H265_HEADERS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/container/flat_hash_map.h"

namespace refold {

// The types of units (table 7-1) that matter here.
inline constexpr uint32_t kH265SequenceSet = 33;
inline constexpr uint32_t kH265PictureSet = 34;

// The two bytes before the payload of a unit (7.3.1.2).
struct H265UnitHeader {
  static constexpr size_t kSize = 2;

  uint32_t type = 0;
  uint32_t layer = 0;
  // TemporalId.
  uint32_t temporal = 0;

  bool is_slice() const { return type <= 9 || (type >= 16 && type <= 21); }
  // IDR_W_RADL and IDR_N_LP.
  bool is_idr() const { return type == 19 || type == 20; }
  bool is_random_access() const { return type >= 16 && type <= 23; }
};

// nullopt if no unit begins like this.
std::optional<H265UnitHeader> ReadH265UnitHeader(std::span<const uint8_t> unit);

// How far the order of each picture that one refers to is from its own, and
// whether it refers to it itself (7.4.8). First those before it, the nearest
// first, and then those after it.
struct H265ReferenceSet {
  struct Picture {
    int32_t distance = 0;
    bool is_used = false;
    bool operator==(const Picture &) const = default;
  };
  std::vector<Picture> before;
  std::vector<Picture> after;
  bool operator==(const H265ReferenceSet &) const = default;
};

// Sizes of blocks are the logarithms of how many samples wide they are. Each
// number is within what the walk can do with it.
struct H265Sequence {
  // chroma_format_idc: 0 for grey, 1 for 4:2:0, 2 for 4:2:2, 3 for 4:4:4.
  uint32_t chroma = 1;
  bool has_separate_planes = false;
  // In samples of luma.
  uint32_t width = 8;
  uint32_t height = 8;
  uint32_t luma_bits = 8;
  uint32_t chroma_bits = 8;
  uint32_t order_bits = 4;
  uint32_t smallest_coding = 3;
  uint32_t tree = 4;
  uint32_t smallest_transform = 2;
  uint32_t largest_transform = 4;
  // max_transform_hierarchy_depth_inter and _intra.
  uint32_t motion_depth = 0;
  uint32_t intra_depth = 0;
  // amp_enabled_flag
  bool has_unequal_halves = false;
  bool has_offsets = false;
  // pcm_enabled_flag, and what belongs to it.
  bool has_samples = false;
  uint32_t luma_sample_bits = 8;
  uint32_t chroma_sample_bits = 8;
  uint32_t smallest_samples = 3;
  uint32_t largest_samples = 3;
  std::vector<H265ReferenceSet> reference_sets;
  bool has_long_term = false;
  // used_by_curr_pic_lt_sps_flag
  std::vector<bool> long_term;
  bool has_temporal_motion = false;
  // An extension that changes what a slice consists of, and that the walk does
  // not know.
  bool is_unknown = false;

  // ChromaArrayType.
  uint32_t planes_chroma() const { return has_separate_planes ? 0 : chroma; }
  // In blocks of the size `tree`.
  uint32_t tree_columns() const { return (width + (1U << tree) - 1) >> tree; }
  uint32_t tree_rows() const { return (height + (1U << tree) - 1) >> tree; }
  bool operator==(const H265Sequence &) const = default;
};

struct H265Parameters {
  uint32_t sequence = 0;
  bool has_dependent_slices = false;
  bool has_output_flag = false;
  uint32_t extra_header_bits = 0;
  bool hides_signs = false;
  bool has_context_choice = false;
  std::array<uint32_t, 2> references = {1, 1};
  int32_t quantizer = 26;
  bool may_skip_transform = false;
  // cu_qp_delta_enabled_flag and diff_cu_qp_delta_depth.
  bool has_quantizer_changes = false;
  uint32_t quantizer_depth = 0;
  bool has_slice_chroma_quantizers = false;
  bool weighs_p = false;
  bool weighs_b = false;
  bool may_be_lossless = false;
  // The first columns and rows of the tiles, in blocks of the sequence's size
  // `tree`, and after them the ends. They depend on the sequence if the tiles
  // are of equal size: then there is only how many.
  bool has_tiles = false;
  bool has_equal_tiles = true;
  uint32_t tile_columns = 1;
  uint32_t tile_rows = 1;
  std::vector<uint32_t> column_widths;
  std::vector<uint32_t> row_heights;
  // entropy_coding_sync_enabled_flag
  bool has_wavefronts = false;
  bool filters_across_slices = false;
  bool has_deblocking_override = false;
  bool has_no_deblocking = false;
  bool has_reordering = false;
  bool has_header_extension = false;
  uint32_t largest_skipped_transform = 2;
  // chroma_qp_offset_list_enabled_flag, diff_cu_chroma_qp_offset_depth and
  // chroma_qp_offset_list_len_minus1 + 1.
  bool has_chroma_quantizers = false;
  uint32_t chroma_quantizer_depth = 0;
  uint32_t chroma_quantizers = 0;
  // As in the sequence.
  bool is_unknown = false;
  bool operator==(const H265Parameters &) const = default;
};

enum class H265SliceType : uint8_t { kB, kP, kI };

struct H265SliceHeader {
  // The id of its picture parameter set.
  uint32_t picture_set = 0;
  bool is_first = false;
  // A dependent slice segment, which has most of its header from the one before
  // and goes on with the contexts of that.
  bool is_dependent = false;
  // The block that it begins with, and the one that the last segment that was
  // not dependent began with (SliceAddrRs).
  uint32_t address = 0;
  uint32_t slice_address = 0;
  uint32_t temporal = 0;
  H265SliceType type = H265SliceType::kI;
  // PicOrderCntVal, counted from any picture.
  int32_t order = 0;
  bool has_luma_offsets = false;
  bool has_chroma_offsets = false;
  std::array<uint32_t, 2> references = {0, 0};
  // mvd_l1_zero_flag
  bool has_no_second_motion = false;
  // initType: which of the three tables of contexts.
  uint32_t context_table = 0;
  uint32_t merge_candidates = 5;
  int32_t quantizer = 26;
  // cu_chroma_qp_offset_enabled_flag
  bool has_chroma_quantizers = false;
  // The sizes of all parts of the data but the last
  // (entry_point_offset_minus1): how many there are, how many bits each has,
  // and where the first begins, in bits from the start of the payload.
  uint32_t part_sizes = 0;
  uint32_t part_size_bits = 0;
  size_t part_sizes_at = 0;
  // Where the data begins, in bytes from the start of the payload.
  size_t data = 0;
  bool operator==(const H265SliceHeader &) const = default;
};

// The parameter sets that a stream has shown so far.
class H265ParameterSets {
 public:
  // Reads `payload` if it is a set: that of a unit of type 33 or 34. One that
  // cannot be read takes the place of the one with its number, if that much of
  // it can be read, and no slice that needs it can be.
  void Read(uint32_t unit_type, std::span<const uint8_t> payload);
  // Takes those of `other` too, in place of others with their ids.
  void Take(const H265ParameterSets &other);

  struct Slice {
    H265Sequence sequence;
    H265Parameters parameters;
    H265SliceHeader header;
  };
  // What a slice's header may leave to those before it.
  class Before {
   public:
    // `slice` is the next one of the stream.
    void Show(const H265UnitHeader &unit, const Slice &slice);

   private:
    friend class H265ParameterSets;

    std::optional<Slice> last_;
    // The order of the last picture that no picture of its temporal layer or
    // below may be left out before (prevTid0Pic, 8.3.1).
    int32_t order_ = 0;
  };
  // Nothing if the header or its sets cannot be read, or have what the walk
  // does not know.
  std::optional<Slice> ReadSlice(const H265UnitHeader &unit,
                                 std::span<const uint8_t> payload,
                                 const Before &before) const;

  // The ids of the two kinds of sets, in the payload of one. nullopt if there
  // is none, or more than there may be.
  static std::optional<uint32_t> IdOf(uint32_t unit_type,
                                      std::span<const uint8_t> payload);

 private:
  absl::flat_hash_map<uint32_t, H265Sequence> sequences_;
  absl::flat_hash_map<uint32_t, H265Parameters> parameters_;
};

}  // namespace refold

#endif  // REFOLD_H265_HEADERS_H_
