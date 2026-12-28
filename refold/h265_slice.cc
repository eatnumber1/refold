// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_slice.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "refold/h264_nal.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_syntax.h"

namespace refold {

namespace {

// Writes `size` into the place of one of the sizes.
void WritePartSize(const H265SliceHeader &header, size_t number, uint64_t size,
                   std::span<uint8_t> payload) {
  size_t at = header.part_sizes_at + number * header.part_size_bits;
  for (uint32_t i = header.part_size_bits; i-- > 0; ++at) {
    uint32_t mask = 0x80U >> at % 8;
    uint32_t byte = payload[at / 8] & ~mask;
    if ((size >> i & 1) != 0) byte |= mask;
    payload[at / 8] = static_cast<uint8_t>(byte);
  }
}

}  // namespace

void FillPartSizes(const H265SliceHeader &header, std::span<const size_t> parts,
                   std::span<uint8_t> payload) {
  if (parts.size() != header.part_sizes) return;
  // The bytes that are put in so that nothing looks like a start code count
  // too.
  std::vector<uint64_t> sizes;
  uint64_t size = 0;
  NalEscaper escaper;
  for (size_t i = header.data; i < payload.size(); ++i) {
    if (sizes.size() == parts.size()) break;
    size += escaper.Step(payload[i]) ? 2 : 1;
    if (i + 1 == parts[sizes.size()]) sizes.push_back(std::exchange(size, 0));
  }
  if (sizes.size() != parts.size()) return;
  for (uint64_t part : sizes) {
    if ((part - 1) >> header.part_size_bits != 0) return;
  }
  for (size_t i = 0; i < sizes.size(); ++i) {
    WritePartSize(header, i, sizes[i] - 1, payload);
  }
}

void ClearPartSizes(const H265SliceHeader &header, std::span<uint8_t> payload) {
  for (size_t i = 0; i < header.part_sizes; ++i) {
    WritePartSize(header, i, 0, payload);
  }
}

bool HasRightPartSizes(const H265SliceHeader &header,
                       std::span<const uint8_t> payload,
                       std::vector<size_t> parts) {
  if (header.part_sizes == 0) return true;
  std::vector<uint8_t> filled(payload.begin(), payload.end());
  ClearPartSizes(header, filled);
  for (size_t &part : parts) part += header.data;
  FillPartSizes(header, parts, filled);
  return std::ranges::equal(filled, payload);
}

std::optional<H265SliceChecker::Found> H265SliceChecker::Check(
    const H265ParameterSets::Slice &slice, std::span<const uint8_t> payload) {
  size_t start = slice.header.data;
  if (start > payload.size()) return std::nullopt;
  picture_.TakeWork();
  if (slice.header.is_dependent) {
    if (!picture_.IsNext(slice)) return std::nullopt;
  } else if (!picture_.GoesOnWith(slice) && !picture_.Begin(slice)) {
    return std::nullopt;
  }
  std::span<const uint8_t> data = payload.subspan(start);
  H264BitsIn bits_in(data);
  H265Syntax in(bits_in, kept_in_, slice.header);
  std::vector<uint8_t> written;
  H264BitsOut bits_out(written);
  H265Syntax out(bits_out, kept_out_, slice.header);
  bool is_right = H265Walk(slice, picture_, in, out).Run();
  size_t bytes = (bits_in.position() + 7) / 8;
  if (!is_right || bytes > data.size() ||
      !std::ranges::equal(written, data.first(bytes))) {
    picture_.Break();
    return std::nullopt;
  }
  return Found{
      .end = start + bytes,
      .has_right_sizes = HasRightPartSizes(slice.header, payload, out.parts()),
      .work = picture_.TakeWork()};
}

H265SliceBeginning LookAtH265Slice(const H265ParameterSets::Slice &slice,
                                   std::span<const uint8_t> payload,
                                   H265Picture &picture) {
  size_t start = slice.header.data;
  if (start >= payload.size()) return {.may_go_on = true, .read = 0};
  if (!picture.Begin(slice)) return {};
  std::span<const uint8_t> data = payload.subspan(start);
  H264BitsIn bits_in(data);
  H265KeptContexts kept_in;
  H265Syntax in(bits_in, kept_in, slice.header);
  std::vector<uint8_t> written;
  H264BitsOut bits_out(written);
  H265KeptContexts kept_out;
  H265Syntax out(bits_out, kept_out, slice.header);
  bool has_ended = H265Walk(slice, picture, in, out).Run();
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
