// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_slice_data.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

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
  static bool OnlyFirst(const H264Place &, bool value) { return value; }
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

void ClearH264Data(const H264ParameterSets::Slice &slice,
                   std::span<uint8_t> header) {
  size_t bits = slice.header.data_bit % 8;
  if (slice.parameters.has_cabac || bits == 0) return;
  header.back() &= static_cast<uint8_t>(0xFF00U >> bits);
}

std::optional<size_t> CheckH264Slice(const H264ParameterSets::Slice &slice,
                                     std::span<const uint8_t> payload) {
  if (!CanWalkH264Slice(slice)) return std::nullopt;
  std::span<const uint8_t> header =
      payload.first(std::min(H264HeaderSize(slice.header), payload.size()));
  std::vector<uint8_t> written(header.begin(), header.end());
  ClearH264Data(slice, written);
  H264SliceRead read;
  if (slice.parameters.has_cabac) {
    H264BitsOut bits(written);
    H264Syntax out(bits, slice.header);
    read = ReadCabacSlice(slice, payload, out);
  } else {
    CavlcBitsOut bits(written, slice.header.data_bit);
    H264Cavlc out(bits, slice);
    read = ReadCavlcSlice(slice, payload, out);
  }
  if (!read.is_slice ||
      !std::ranges::equal(written, payload.first(read.end))) {
    return std::nullopt;
  }
  return read.end;
}

H264SliceBeginning LookAtH264Slice(const H264ParameterSets::Slice &slice,
                                   std::span<const uint8_t> payload) {
  if (!CanWalkH264Slice(slice)) return {};
  if (H264HeaderSize(slice.header) >= payload.size()) {
    return {.may_go_on = true, .read = 0};
  }
  Nothing nothing;
  H264SliceRead read = ReadH264Slice(slice, payload, nothing);
  size_t least = read.macroblocks / 2;
  if (read.ran_out) {
    return {.may_go_on = true, .read = std::max(payload.size(), least)};
  }
  // Only zeros may come after the end.
  bool may_go_on =
      read.is_slice &&
      std::ranges::all_of(payload.subspan(read.end),
                          [](uint8_t byte) { return byte == 0; });
  return {.may_go_on = may_go_on, .read = std::max(read.end, least)};
}

}  // namespace refold
