// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the walk over a slice's macroblocks (refold/h264_slice.h) needs of the
// parameter sets and of the slice's own header (ITU-T H.264, 7.3.2.1, 7.3.2.2
// and 7.3.3).
//
// The bytes of these are kept as they are, and both who takes a stream apart
// and who makes it again read them here. So a mistake in them costs space, or a
// stream that is not taken apart, and never data.
#ifndef REFOLD_H264_HEADERS_H_
#define REFOLD_H264_HEADERS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/container/flat_hash_map.h"

namespace refold {

// The bits of a payload, the first one first. Past the end it reads zeros, and
// says so.
class H264Bits {
 public:
  explicit H264Bits(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  // Whether nothing was read past the end, or was too long for its kind.
  bool ok() const { return ok_; }
  size_t position() const { return at_; }

  bool Bit();
  // `count` is at most 32.
  uint32_t Bits(uint32_t count);
  // The codes ue(v) and se(v) (9.1).
  uint32_t Unsigned();
  int32_t Signed();
  // Whether anything stands before the stop bit (more_rbsp_data).
  bool HasMore() const;

 private:
  std::span<const uint8_t> bytes_;
  size_t at_ = 0;
  bool ok_ = true;
};

// Each number is within what the standard allows, so that what is computed from
// them does not overflow.
struct H264Sequence {
  // chroma_format_idc: 0 for grey, 1 for 4:2:0, 2 for 4:2:2, 3 for 4:4:4.
  uint32_t chroma = 1;
  uint32_t luma_bits = 8;
  uint32_t chroma_bits = 8;
  bool separate_planes = false;
  uint32_t frame_number_bits = 4;
  uint32_t order_type = 0;
  uint32_t order_bits = 4;
  bool has_no_order_deltas = false;
  // In macroblocks. The height is that of a field if there may be fields.
  uint32_t width = 1;
  uint32_t height = 1;
  bool has_fields = false;
  // Pairs of macroblocks choose between fields and frames (MBAFF).
  bool has_field_pairs = false;
  bool direct_8x8 = false;
};

struct H264Parameters {
  uint32_t sequence = 0;
  bool has_cabac = false;
  bool has_order_delta = false;
  bool has_slice_groups = false;
  std::array<uint32_t, 2> references = {1, 1};
  bool weighs_p = false;
  uint32_t weighs_b = 0;
  int32_t quantizer = 26;
  bool has_deblocking = false;
  bool has_redundant_pictures = false;
  bool has_8x8 = false;
};

enum class H264SliceType : uint8_t { kP, kB, kI };

struct H264SliceHeader {
  // The id of its picture parameter set.
  uint32_t picture_set = 0;
  uint32_t first_macroblock = 0;
  H264SliceType type = H264SliceType::kI;
  bool is_field = false;
  // frame_num: that of the slice before, one more, or 0 (7.4.3).
  uint32_t frame_number = 0;
  // How many pictures each list has.
  std::array<uint32_t, 2> references = {0, 0};
  // Which of the four tables of contexts: 0 for I, else cabac_init_idc + 1.
  uint32_t context_table = 0;
  int32_t quantizer = 26;
  // Where the data begins, in bits from the start of the payload.
  size_t data_bit = 0;
};

// The parameter sets that a stream has shown so far.
class H264ParameterSets {
 public:
  // Reads `payload` if it is a set: that of a unit of type 7 or 8. One that
  // cannot be read takes the place of the one with its number, if that much of
  // it can be read, and no slice that needs it can be.
  void Read(uint32_t unit_type, std::span<const uint8_t> payload);
  // Takes those of `other` too, in place of others with their ids.
  void Take(const H264ParameterSets &other);

  struct Slice {
    H264Sequence sequence;
    H264Parameters parameters;
    H264SliceHeader header;
  };
  // Of a unit of type 1 or 5 whose nal_ref_idc is `reference`. Nothing if its
  // header or its sets cannot be read, or have what the walk does not know.
  std::optional<Slice> ReadSlice(uint32_t unit_type, uint32_t reference,
                                 std::span<const uint8_t> payload) const;

 private:
  absl::flat_hash_map<uint32_t, H264Sequence> sequences_;
  absl::flat_hash_map<uint32_t, H264Parameters> parameters_;
};

}  // namespace refold

#endif  // REFOLD_H264_HEADERS_H_
