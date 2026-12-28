// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_slice.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/h264_headers.h"
#include "refold/h264_syntax.h"

namespace refold {

bool CanWalkH264Slice(const H264ParameterSets::Slice &slice) {
  return slice.parameters.has_cabac && slice.sequence.chroma != 3 &&
         !slice.header.is_field && !slice.sequence.has_field_pairs;
}

namespace {

// The side of a walk that only reads.
class Nothing {
 public:
  static bool Skipped(const H264Place &, uint32_t, bool value) { return value; }
  static bool EndOfSlice(const H264Place &, bool value) { return value; }
  static bool Transform8x8(const H264Place &, uint32_t, bool value) {
    return value;
  }
  static uint8_t Type(const H264Place &, uint32_t, uint8_t value) {
    return value;
  }
  static uint8_t QuarterType(const H264Place &, uint8_t value) { return value; }
  static uint32_t Reference(const H264Place &, uint32_t, uint32_t value) {
    return value;
  }
  static int32_t Motion(const H264Place &, uint32_t, uint32_t, int32_t value) {
    return value;
  }
  static int8_t IntraMode(const H264Place &, int8_t value) { return value; }
  static uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t value) {
    return value;
  }
  static bool HasLuma(const H264Place &, uint32_t, bool value) { return value; }
  static uint8_t HasChroma(const H264Place &, uint32_t, uint32_t,
                           uint8_t value) {
    return value;
  }
  static int32_t QuantizerChange(const H264Place &, bool, int32_t value) {
    return value;
  }
  static void Levels(const H264Place &, H264Block, uint32_t, uint32_t,
                     H264Levels &) {}
  static uint8_t Padding(uint8_t value) { return value; }
  static void Samples(std::span<uint8_t>) {}
};

}  // namespace

std::optional<size_t> CheckH264Slice(const H264ParameterSets::Slice &slice,
                                     std::span<const uint8_t> payload) {
  if (!CanWalkH264Slice(slice)) return std::nullopt;
  // cabac_alignment_one_bit fills the header's last byte.
  size_t start = (slice.header.data_bit + 7) / 8;
  if (start > payload.size()) return std::nullopt;
  std::span<const uint8_t> data = payload.subspan(start);
  H264BitsIn bits_in(data);
  H264Syntax in(bits_in, slice.header);
  std::vector<uint8_t> written;
  H264BitsOut bits_out(written);
  H264Syntax out(bits_out, slice.header);
  if (!H264Walk(slice, in, out).Run()) return std::nullopt;
  size_t bytes = (bits_in.position() + 7) / 8;
  if (bytes > data.size()) return std::nullopt;
  if (!std::ranges::equal(written, data.first(bytes))) return std::nullopt;
  return start + bytes;
}

H264SliceBeginning LookAtH264Slice(const H264ParameterSets::Slice &slice,
                                   std::span<const uint8_t> payload) {
  if (!CanWalkH264Slice(slice)) return {};
  size_t start = (slice.header.data_bit + 7) / 8;
  if (start >= payload.size()) return {.may_go_on = true, .read = 0};
  std::span<const uint8_t> data = payload.subspan(start);
  H264BitsIn bits_in(data);
  H264Syntax in(bits_in, slice.header);
  Nothing nothing;
  bool has_ended = H264Walk(slice, in, nothing).Run() && bits_in.is_exact();
  // It went on into what is not here.
  if (!bits_in.ok()) return {.may_go_on = true, .read = payload.size()};
  // Only zeros may come after the end.
  size_t bytes = (bits_in.position() + 7) / 8;
  bool may_go_on =
      has_ended && std::ranges::all_of(data.subspan(bytes),
                                       [](uint8_t byte) { return byte == 0; });
  return {.may_go_on = may_go_on, .read = start + bytes};
}

}  // namespace refold
