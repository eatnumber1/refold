// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_disc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "absl/log/check.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"

namespace refold {
namespace {

using TrackType = CdSheet::TrackType;

void AppendData(std::vector<uint8_t> &image, CdSectorKind kind,
                uint32_t position, std::mt19937 &random) {
  std::vector<uint8_t> payload(CdPayloadBytes(kind));
  // Few enough values that it can be compressed.
  std::ranges::generate(payload,
                        [&] { return static_cast<uint8_t>(random() % 16); });
  if (kind == CdSectorKind::kMode2Form1) payload[2] = 0x08;
  if (kind == CdSectorKind::kMode2Form2) payload[2] = 0x20;
  std::array<uint8_t, kCdSectorBytes> sector;
  CdAddress address = {0, static_cast<uint8_t>(2 + position / 75),
                       static_cast<uint8_t>(position % 75)};
  CHECK_OK(RebuildCdSector(kind, address, payload, sector));
  image.insert(image.end(), sector.begin(), sector.end());
}

// A tone with a little noise, in little-endian stereo.
void AppendTone(std::vector<uint8_t> &image, size_t sectors,
                std::mt19937 &random) {
  for (size_t i = 0; i < sectors * kCdSectorBytes / 4; ++i) {
    double angle = static_cast<double>(i) * 0.05;
    for (double level : {9000.0, 5000.0}) {
      int sample = static_cast<int>(level * std::sin(angle)) +
                   static_cast<int>(random() % 9);
      image.push_back(static_cast<uint8_t>(sample));
      image.push_back(static_cast<uint8_t>(sample >> 8));
    }
  }
}

}  // namespace

FakeDisc MixedDisc() {
  std::mt19937 random(1);
  FakeDisc disc;
  std::vector<uint8_t> &image = disc.image;
  for (uint32_t i = 0; i < 33; ++i) {
    AppendData(image, CdSectorKind::kMode1, i, random);
  }
  // A wrong ECC, and a sector whose sync pattern is damaged.
  image[5 * kCdSectorBytes + 2351] ^= 1;
  image[6 * kCdSectorBytes + 3] ^= 1;
  disc.tracks.push_back(
      {.type = TrackType::kMode1, .sector_bytes = 2352, .sectors = 33});

  for (uint32_t i = 0; i < 18; ++i) {
    AppendData(image,
               std::array{CdSectorKind::kMode2Form1, CdSectorKind::kMode2Form2,
                          CdSectorKind::kMode2}[i % 3],
               i, random);
  }
  disc.tracks.push_back({.type = TrackType::kMode2,
                         .sector_bytes = 2352,
                         .sectors = 18,
                         .pregap = 150});

  // Silence, then a tone.
  image.resize(image.size() + 50 * kCdSectorBytes);
  AppendTone(image, 41, random);
  disc.tracks.push_back({.type = TrackType::kAudio,
                         .sector_bytes = 2352,
                         .sectors = 91,
                         .pregap = 50,
                         .pregap_in_image = true});

  // Nothing makes noise smaller.
  for (size_t i = 0; i < 14 * kCdSectorBytes; ++i) {
    image.push_back(static_cast<uint8_t>(random()));
  }
  disc.tracks.push_back({.type = TrackType::kAudio,
                         .sector_bytes = 2352,
                         .sectors = 14,
                         .postgap = 3});
  return disc;
}

}  // namespace refold
