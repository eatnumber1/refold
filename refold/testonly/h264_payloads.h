// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Headers of H.264 that no encoder here writes, by hand (ITU-T H.264, 7.3.2.1,
// 7.3.2.2 and 7.3.3).
#ifndef REFOLD_TESTONLY_H264_PAYLOADS_H_
#define REFOLD_TESTONLY_H264_PAYLOADS_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "refold/h264_headers.h"

namespace refold {

// Writes the bits of a payload, the first one first.
class H264PayloadBits {
 public:
  // The lowest `count` of `value`.
  H264PayloadBits &Bits(uint32_t value, uint32_t count);
  H264PayloadBits &Bit(bool value) { return Bits(value ? 1 : 0, 1); }
  // The codes ue(v) and se(v).
  H264PayloadBits &Unsigned(uint32_t value);
  H264PayloadBits &Signed(int32_t value);
  size_t size() const { return size_; }
  // With ones up to the next byte (cabac_alignment_one_bit).
  std::vector<uint8_t> Aligned() const;
  // With zeros up to the next byte.
  const std::vector<uint8_t> &bytes() const { return bytes_; }
  // With the stop bit.
  std::vector<uint8_t> Payload() const;

 private:
  std::vector<uint8_t> bytes_;
  size_t size_ = 0;
};

// Sets with number 0 that say what the struct does. That of the sequence is of
// High profile 4:2:2, and keeps four pictures if `sequence` does not say how
// many. Slice groups are of the first type. A list of scaling weights that is
// one of H264DefaultScaling() is said to be that.
std::vector<uint8_t> SequencePayload(const H264Sequence &sequence,
                                     bool may_leave_out_pictures = false);
std::vector<uint8_t> ParametersPayload(const H264Parameters &parameters);

// What a slice's header says beyond H264ParameterSets::Slice.
struct H264SlicePlace {
  uint32_t unit_type = 1;
  // nal_ref_idc.
  uint32_t reference = 1;
  uint32_t frame_number = 0;
  uint32_t order = 0;
};
// The header of a slice of the sets with number 0, up to its data.
H264PayloadBits SliceHeader(const H264ParameterSets::Slice &slice,
                            const H264SlicePlace &place);
// The same as the bytes that WriteH264Slice() goes on after. Sets
// `slice.header.data_bit`.
std::vector<uint8_t> BeginSlice(H264ParameterSets::Slice &slice,
                                const H264SlicePlace &place);

}  // namespace refold

#endif  // REFOLD_TESTONLY_H264_PAYLOADS_H_
