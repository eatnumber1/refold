// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of a slice from and to its elements, in either of the two ways that
// H.264 has to code them: CABAC (refold/h264_syntax.h) and CAVLC
// (refold/h264_cavlc.h).
#ifndef REFOLD_H264_SLICE_DATA_H_
#define REFOLD_H264_SLICE_DATA_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/h264_cavlc.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

// The first bytes of a slice's payload: its header, and what fills the last of
// them. That is for CABAC cabac_alignment_one_bit, and for CAVLC the first bits
// of the data.
inline size_t H264HeaderSize(const H264SliceHeader &header) {
  return (header.data_bit + 7) / 8;
}

struct H264SliceRead {
  // Whether all of it was there, and WriteH264Slice() makes the same bytes
  // again of the elements.
  bool is_slice = false;
  // More bytes might have made it one.
  bool ran_out = false;
  // How many bytes of the payload it is. Any may come after them for CABAC, and
  // only zeros for CAVLC.
  size_t end = 0;
  // How many macroblocks were looked at.
  size_t macroblocks = 0;
};

// For each of the two ways: what ReadH264Slice() does.
template <class Out>
H264SliceRead ReadCabacSlice(const H264ParameterSets::Slice &slice,
                             std::span<const uint8_t> payload, Out &out) {
  size_t start = H264HeaderSize(slice.header);
  if (start >= payload.size()) return {.ran_out = true};
  H264BitsIn bits(payload.subspan(start));
  H264Syntax in(bits, slice.header);
  H264Walk walk(slice, in, out);
  bool has_ended = walk.Run();
  return {.is_slice = has_ended && bits.is_exact() && bits.ok(),
          .ran_out = !bits.ok(),
          .end = start + (bits.position() + 7) / 8,
          .macroblocks = walk.macroblocks()};
}
template <class Out>
H264SliceRead ReadCavlcSlice(const H264ParameterSets::Slice &slice,
                             std::span<const uint8_t> payload, Out &out) {
  if (slice.header.data_bit >= payload.size() * 8) return {.ran_out = true};
  CavlcBitsIn bits(payload, slice.header.data_bit);
  H264Cavlc in(bits, slice);
  H264Walk walk(slice, in, out);
  bool has_ended = walk.Run();
  return {.is_slice = has_ended && bits.ok(),
          .ran_out = bits.ran_out(),
          .end = (bits.position() + 7) / 8,
          .macroblocks = walk.macroblocks()};
}

// Gives the elements of a slice to a side of H264Walk. `payload` is what
// `slice` was read from, and CanWalkH264Slice(slice) must be true.
template <class Out>
H264SliceRead ReadH264Slice(const H264ParameterSets::Slice &slice,
                            std::span<const uint8_t> payload, Out &out) {
  return slice.parameters.has_cabac ? ReadCabacSlice(slice, payload, out)
                                    : ReadCavlcSlice(slice, payload, out);
}

// Leaves the bits of the header in its last byte, and none of the data.
void ClearH264Data(const H264ParameterSets::Slice &slice,
                   std::span<uint8_t> header);

// Makes a slice of its elements, which the side `in` gives. `payload` has the
// header, as ClearH264Data() leaves it. False if they are none that a slice may
// have.
template <class In>
bool WriteH264Slice(const H264ParameterSets::Slice &slice, In &in,
                    std::vector<uint8_t> &payload) {
  if (slice.parameters.has_cabac) {
    H264BitsOut bits(payload);
    H264Syntax out(bits, slice.header);
    return H264Walk(slice, in, out).Run();
  }
  size_t begin = slice.header.data_bit;
  if (begin % 8 != 0 && (payload.back() & (0xFFU >> begin % 8)) != 0) {
    return false;
  }
  CavlcBitsOut bits(payload, begin);
  H264Cavlc out(bits, slice);
  return H264Walk(slice, in, out).Run() && bits.ok();
}

// How many bytes of `payload`, which `slice` was read from, the slice is, if
// those after its header come out again of its elements. Zeros may come after
// them.
std::optional<size_t> CheckH264Slice(const H264ParameterSets::Slice &slice,
                                     std::span<const uint8_t> payload);

struct H264SliceBeginning {
  // False if no slice begins like this.
  bool may_go_on = false;
  // How many bytes it took to see, or half as many as the macroblocks if that is
  // more: a few bits can skip a whole picture, and that takes time too.
  size_t read = 0;
};

// Looks at the first bytes of a payload, which `slice` was read from. More have
// to follow. Bytes that are no slice are mostly found out long before the end
// that they seem to have.
H264SliceBeginning LookAtH264Slice(const H264ParameterSets::Slice &slice,
                                   std::span<const uint8_t> payload);

}  // namespace refold

#endif  // REFOLD_H264_SLICE_DATA_H_
