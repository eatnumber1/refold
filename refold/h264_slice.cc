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
  std::vector<uint8_t> written;
  H264BitsOut bits_out(written);
  H264Syntax out(bits_out, slice.header);
  bool has_ended = H264Walk(slice, in, out).Run();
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
