// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/wave_file.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

constexpr uint64_t kRiffHeaderBytes = 12;
constexpr uint64_t kChunkHeaderBytes = 8;
constexpr size_t kFormatBytes = 16;
// Files have a handful. It bounds the time that a damaged one can take.
constexpr int kMaxChunks = 1000;

uint32_t NumberOf(std::span<const uint8_t> bytes) {
  uint32_t number = 0;
  for (size_t i = bytes.size(); i > 0; --i) number = number << 8 | bytes[i - 1];
  return number;
}

bool HasTag(std::span<const uint8_t, 4> bytes, std::string_view tag) {
  return std::ranges::equal(bytes, tag, {}, {},
                            [](char c) { return static_cast<uint8_t>(c); });
}

// Without where they are. Empty if they are compressed.
std::optional<WaveSamples> SamplesOfFormat(
    std::span<const uint8_t, kFormatBytes> format) {
  uint32_t encoding = NumberOf(format.subspan<0, 2>());
  WaveSamples samples = {.channels = NumberOf(format.subspan<2, 2>()),
                         .rate = NumberOf(format.subspan<4, 4>()),
                         .bits = NumberOf(format.subspan<14, 2>())};
  // Of 16 bits, WAVE_FORMAT_EXTENSIBLE says no more about the samples than
  // these do, but for encodings that no 16 bits are used for.
  if (encoding == 1 || (encoding == 0xFFFE && samples.bits == 16)) {
    return samples;
  }
  return std::nullopt;
}

}  // namespace

absl::StatusOr<std::optional<WaveSamples>> FindWaveSamples(const Bytes &file) {
  uint64_t size = file.size();
  std::array<uint8_t, kRiffHeaderBytes> riff;
  if (size < riff.size()) return std::nullopt;
  RETURN_IF_ERROR(file.ReadAt(0, riff));
  if (!HasTag(std::span(riff).first<4>(), "RIFF") ||
      !HasTag(std::span(riff).last<4>(), "WAVE")) {
    return std::nullopt;
  }

  std::optional<WaveSamples> samples;
  uint64_t offset = riff.size();
  for (int i = 0; i < kMaxChunks && size - offset >= kChunkHeaderBytes; ++i) {
    std::array<uint8_t, kChunkHeaderBytes> header;
    RETURN_IF_ERROR(file.ReadAt(offset, header));
    offset += header.size();
    uint64_t left = size - offset;
    uint64_t chunk = NumberOf(std::span(header).last<4>());
    std::span<const uint8_t, 4> tag = std::span(header).first<4>();
    if (HasTag(tag, "data")) {
      if (samples.has_value()) {
        samples->offset = offset;
        samples->size = std::min(chunk, left);
      }
      return samples;
    }
    if (HasTag(tag, "fmt ")) {
      std::array<uint8_t, kFormatBytes> format;
      if (chunk < format.size() || left < format.size()) return std::nullopt;
      RETURN_IF_ERROR(file.ReadAt(offset, format));
      samples = SamplesOfFormat(format);
    }
    // A chunk of an odd length has a byte after it.
    offset += std::min(chunk + chunk % 2, left);
  }
  return std::nullopt;
}

absl::StatusOr<std::optional<WaveSamples>> FindCdSamples(const Bytes &file) {
  ASSIGN_OR_RETURN(std::optional<WaveSamples> samples, FindWaveSamples(file));
  if (samples.has_value() && samples->channels == 2 && samples->bits == 16 &&
      samples->rate == 44'100) {
    return samples;
  }
  return std::nullopt;
}

}  // namespace refold
