// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_runs.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "refold/core/encoding.h"

namespace refold {
namespace {

constexpr unsigned kKindBits = 3;

// Two digits.
bool IsBcdBelow(uint8_t byte, uint8_t end) {
  return (byte & 0xF) < 10 && byte < end;
}
uint32_t FromBcd(uint8_t byte) {
  return uint32_t{10} * (byte >> 4) + (byte & 0xF);
}
uint8_t ToBcd(uint32_t number) {
  return static_cast<uint8_t>(number / 10 * 16 + number % 10);
}

}  // namespace

std::optional<uint64_t> FrameOf(const std::array<uint8_t, 3> &address) {
  if (!IsBcdBelow(address[0], 0xA0) || !IsBcdBelow(address[1], 0x60) ||
      !IsBcdBelow(address[2], 0x75)) {
    return std::nullopt;
  }
  return (FromBcd(address[0]) * 60 + FromBcd(address[1])) * 75 +
         FromBcd(address[2]);
}

std::array<uint8_t, 3> AddressOfFrame(uint64_t frame) {
  auto number = static_cast<uint32_t>(frame);
  return {ToBcd(number / (60 * 75)), ToBcd(number / 75 % 60),
          ToBcd(number % 75)};
}

bool CdRun::Step(CdRunKind next_kind, uint64_t next_frame) {
  if (next_kind != kind) return false;
  if (HasFrame(kind) && next_frame != frame + count) return false;
  ++count;
  return true;
}

uint64_t ExpectedFrame(uint64_t expected, const CdRun &run) {
  return (HasFrame(run.kind) ? run.frame : expected) + run.count;
}

CodedCdRun CodeCdRun(const CdRun &run, uint64_t expected) {
  return {.count_and_kind =
              (run.count << kKindBits) | static_cast<uint64_t>(run.kind),
          .distance = HasFrame(run.kind) ? DistanceOf(expected, run.frame) : 0};
}

std::optional<CdRun> DecodeCdRun(const CodedCdRun &coded, uint64_t expected) {
  CdRun run = {.kind = KindOf(coded),
               .count = coded.count_and_kind >> kKindBits,
               .frame = 0};
  if (run.count == 0 || run.count > kMaxCdSectors) return std::nullopt;
  if (!HasFrame(run.kind)) return run;
  run.frame = PlaceAt(expected, coded.distance);
  if (run.frame >= kCdFrames || run.count > kCdFrames - run.frame) {
    return std::nullopt;
  }
  return run;
}

CdStreamBytes BytesOfSector(CdRunKind kind) {
  switch (kind) {
    case CdRunKind::kAudio:
      return {0, 0, 0, 2352};
    case CdRunKind::kWhole:
      return {0, 2352, 0, 0};
    case CdRunKind::kMode0:
      return {0, 0, 0, 0};
    case CdRunKind::kMode1:
      return {2048, 0, 0, 0};
    case CdRunKind::kMode2:
      return {0, 2336, 0, 0};
    case CdRunKind::kMode2Form1:
      return {2048, 0, 4, 0};
    case CdRunKind::kMode2Form2:
    case CdRunKind::kMode2Form2NoEdc:
      return {0, 2324, 4, 0};
  }
}

CdStreamBytes After(CdStreamBytes places, CdRunKind kind, uint64_t count) {
  CdStreamBytes sector = BytesOfSector(kind);
  for (size_t i = 0; i < kCdStreams; ++i) places[i] += count * sector[i];
  return places;
}

}  // namespace refold
