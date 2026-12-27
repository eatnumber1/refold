// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/subchannel_predictor.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace refold {
namespace {

constexpr size_t kChannelBytes = 12;
constexpr size_t kCheckedBytes = 10;
// Where the time on the disc has its last part, in sectors of a kind other than
// kPlace too.
constexpr size_t kFrameAt = 9;
constexpr uint32_t kFramesInSecond = 75;
constexpr uint32_t kFramesInMinute = 60 * kFramesInSecond;
// Where the two digits of the minutes begin again.
constexpr uint32_t kFramesInAll = 100 * kFramesInMinute;

uint8_t ToBcd(uint32_t number) {
  return static_cast<uint8_t>(number / 10 * 16 + number % 10);
}

std::optional<uint32_t> FromBcd(uint8_t byte, uint32_t end) {
  uint32_t high = byte >> 4;
  uint32_t low = byte & 0xF;
  uint32_t number = high * 10 + low;
  if (high > 9 || low > 9 || number >= end) return std::nullopt;
  return number;
}

void PutTime(uint32_t frames, std::span<uint8_t, 3> out) {
  out[0] = ToBcd(frames / kFramesInMinute);
  out[1] = ToBcd(frames / kFramesInSecond % 60);
  out[2] = ToBcd(frames % kFramesInSecond);
}

std::optional<uint32_t> TimeOf(std::span<const uint8_t, 3> bytes) {
  std::optional<uint32_t> minute = FromBcd(bytes[0], 100);
  std::optional<uint32_t> second = FromBcd(bytes[1], 60);
  std::optional<uint32_t> frame = FromBcd(bytes[2], kFramesInSecond);
  if (!minute.has_value() || !second.has_value() || !frame.has_value()) {
    return std::nullopt;
  }
  return *minute * kFramesInMinute + *second * kFramesInSecond + *frame;
}

// The CRC-16 of the last two bytes of channel Q, which has it inverted.
uint16_t CrcOf(std::span<const uint8_t, kCheckedBytes> bytes) {
  uint32_t crc = 0;
  for (uint8_t byte : bytes) {
    crc ^= uint32_t{byte} << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc << 1) ^ ((crc & 0x8000) != 0 ? 0x1021U : 0U);
    }
    crc &= 0xFFFF;
  }
  return static_cast<uint16_t>(~crc);
}

}  // namespace

SubchannelSector SubchannelPredictor::Predict(SubchannelKind kind) const {
  SubchannelSector sector = {};
  if (is_pause_) std::fill_n(sector.begin(), kChannelBytes, uint8_t{0xFF});
  if (!has_place_) return sector;

  std::span<uint8_t, kChannelBytes> q =
      std::span(sector).subspan<kChannelBytes, kChannelBytes>();
  uint32_t age = place_.age % kFramesInAll;
  uint32_t on_disc = (place_.on_disc + age) % kFramesInAll;
  if (kind == SubchannelKind::kPlace) {
    // The time in the track runs down to its start in the gap, index 0.
    uint32_t moved = place_.index == 0 ? kFramesInAll - age : age;
    q[0] = place_.control;
    q[1] = place_.track;
    q[2] = place_.index;
    PutTime((place_.in_track + moved) % kFramesInAll, q.subspan<3, 3>());
    PutTime(on_disc, q.subspan<7, 3>());
  } else {
    std::ranges::copy(numbers_[static_cast<size_t>(kind)], q.begin());
    // The control bits are the track's.
    q[0] = static_cast<uint8_t>((q[0] & 0x0F) | (place_.control & 0xF0));
    q[kFrameAt] = ToBcd(on_disc % kFramesInSecond);
  }
  uint16_t crc = CrcOf(q.first<kCheckedBytes>());
  q[10] = static_cast<uint8_t>(crc >> 8);
  q[11] = static_cast<uint8_t>(crc & 0xFF);
  return sector;
}

SubchannelKind SubchannelPredictor::KindOf(
    std::span<const uint8_t, kSubchannelBytes> actual) const {
  SubchannelKind best = SubchannelKind::kPlace;
  int most = -1;
  for (uint8_t i = 0; i < kSubchannelKinds; ++i) {
    SubchannelKind kind = static_cast<SubchannelKind>(i);
    SubchannelSector predicted = Predict(kind);
    int right = 0;
    for (size_t at = 0; at < kSubchannelBytes; ++at) {
      if (predicted[at] == actual[at]) ++right;
    }
    if (right <= most) continue;
    most = right;
    best = kind;
  }
  return best;
}

void SubchannelPredictor::Update(
    std::span<const uint8_t, kSubchannelBytes> actual) {
  int ones = 0;
  for (uint8_t byte : actual.first<kChannelBytes>())
    ones += std::popcount(byte);
  is_pause_ = ones > 48;
  if (has_place_) place_.age = (place_.age + 1) % kFramesInAll;

  std::span<const uint8_t, kChannelBytes> q =
      actual.subspan<kChannelBytes, kChannelBytes>();
  // One that was read wrong says nothing about the next.
  uint16_t crc = CrcOf(q.first<kCheckedBytes>());
  if (q[10] != crc >> 8 || q[11] != (crc & 0xFF)) return;
  switch (q[0] & 0x0F) {
    case 1: {
      std::optional<uint32_t> in_track = TimeOf(q.subspan<3, 3>());
      std::optional<uint32_t> on_disc = TimeOf(q.subspan<7, 3>());
      if (!in_track.has_value() || !on_disc.has_value()) return;
      has_place_ = true;
      place_ = {.control = q[0],
                .track = q[1],
                .index = q[2],
                .in_track = *in_track,
                .on_disc = *on_disc,
                .age = 1};
      return;
    }
    case 2:
    case 3:
      std::ranges::copy(q.first<9>(), numbers_[(q[0] & 0x0F) - 1U].begin());
      return;
    default:
      return;
  }
}

}  // namespace refold
