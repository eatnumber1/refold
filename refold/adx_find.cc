// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adx_find.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/adx_model.h"
#include "refold/core/bytes.h"
#include "refold/sound_model.h"

namespace refold {
namespace {

constexpr size_t kHeaderBytes = 18;
// It stands just before the first frame.
constexpr std::string_view kMark = "(c)CRI";

struct Header {
  uint64_t frames_at = 0;
  // Of each channel.
  uint64_t frames = 0;
  AdxFormat format;
};

uint32_t BigEndian(std::span<const uint8_t> bytes) {
  uint32_t value = 0;
  for (uint8_t byte : bytes) value = value << 8 | byte;
  return value;
}

// Of a header that begins with these bytes. The filter follows from the rate of
// the sound and the frequency below which it takes little away, by the formula
// of the format. It is stored as whole numbers, so it need not come out the
// same everywhere.
std::optional<Header> HeaderOf(std::span<const uint8_t, kHeaderBytes> bytes) {
  constexpr uint8_t kUsualEncoding = 3;
  if (bytes[0] != 0x80 || bytes[1] != 0 || bytes[4] != kUsualEncoding ||
      bytes[5] != kAdxFrameBytes || bytes[6] != 4 || bytes[7] == 0 ||
      bytes[7] > kMostSoundChannels) {
    return std::nullopt;
  }
  uint32_t rate = BigEndian(bytes.subspan<8, 4>());
  uint32_t samples = BigEndian(bytes.subspan<12, 4>());
  uint32_t low = BigEndian(bytes.subspan<16, 2>());
  uint32_t frames_at = BigEndian(bytes.subspan<2, 2>()) + 4;
  if (samples == 0 || rate == 0 || low > rate / 2 ||
      frames_at < kHeaderBytes + kMark.size()) {
    return std::nullopt;
  }
  double a = std::numbers::sqrt2 - std::cos(2 * std::numbers::pi * low / rate);
  double b = std::numbers::sqrt2 - 1;
  double c = (a - std::sqrt((a + b) * (a - b))) / b;
  return Header{
      .frames_at = frames_at,
      .frames = (uint64_t{samples} + kAdxFrameSamples - 1) / kAdxFrameSamples,
      .format = {.channels = bytes[7],
                 .last = static_cast<int16_t>(c * 8192),
                 .before = static_cast<int16_t>(-c * c * 4096)}};
}

}  // namespace

absl::StatusOr<std::vector<AdxSound>> FindAdx(const Bytes &bytes) {
  constexpr uint64_t kReadBytes = uint64_t{1} << 20;
  std::vector<AdxSound> found;
  std::vector<uint8_t> block;
  for (uint64_t begin = 0; begin + kHeaderBytes <= bytes.size();
       begin += kReadBytes) {
    // With what the last headers have of the next block.
    block.resize(std::min(kReadBytes + kHeaderBytes - 1, bytes.size() - begin));
    RETURN_IF_ERROR(bytes.ReadAt(begin, block));
    std::span<const uint8_t> all = block;
    for (size_t at = 0; at + kHeaderBytes <= all.size(); ++at) {
      if (all[at] != 0x80) continue;
      std::optional<Header> header =
          HeaderOf(all.subspan(at).first<kHeaderBytes>());
      if (!header.has_value()) continue;
      uint64_t offset = begin + at + header->frames_at;
      if (offset >= bytes.size() ||
          (!found.empty() &&
           begin + at < found.back().offset + found.back().size)) {
        continue;
      }
      std::array<uint8_t, kMark.size()> mark;
      RETURN_IF_ERROR(bytes.ReadAt(offset - mark.size(), mark));
      if (!std::ranges::equal(mark, bedrock::BlobOf(kMark))) continue;
      uint64_t together = header->format.channels * kAdxFrameBytes;
      uint64_t frames =
          std::min(header->frames, (bytes.size() - offset) / together);
      if (frames == 0) continue;
      found.push_back({.offset = offset,
                       .size = frames * together,
                       .format = header->format});
    }
  }
  return found;
}

}  // namespace refold
