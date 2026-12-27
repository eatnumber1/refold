// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_cd_image.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "bedrock/span_of.h"
#include "refold/cd_runs.h"
#include "refold/cd_sector.h"

namespace refold {
namespace {

void AppendSector(CdSectorKind kind, uint64_t frame, std::string_view payload,
                  std::string &image) {
  std::array<uint8_t, kCdSectorBytes> sector;
  CHECK_OK(RebuildCdSector(kind, AddressOfFrame(frame),
                           bedrock::BlobOf(payload), sector));
  image.append(sector.begin(), sector.end());
}

}  // namespace

std::string MakeCdSectors(CdSectorKind kind, size_t count, uint64_t frame,
                          std::mt19937 &random, uint32_t values) {
  std::string image;
  for (size_t i = 0; i < count; ++i) {
    std::string payload;
    while (payload.size() < CdPayloadBytes(kind)) {
      payload.push_back(static_cast<char>(random() % values));
    }
    if (kind == CdSectorKind::kMode2Form1) payload[2] = 0x08;
    if (kind == CdSectorKind::kMode2Form2 ||
        kind == CdSectorKind::kMode2Form2NoEdc) {
      payload[2] = 0x20;
    }
    AppendSector(kind, frame + i, payload, image);
  }
  return image;
}

std::string MakeMode1Image(std::string_view data) {
  std::string image;
  size_t size = CdPayloadBytes(CdSectorKind::kMode1);
  for (uint64_t frame = 150; !data.empty(); ++frame) {
    AppendSector(CdSectorKind::kMode1, frame, data.substr(0, size), image);
    data.remove_prefix(size);
  }
  return image;
}

std::string MakeCdImage() {
  std::mt19937 random(7);
  std::string image;
  uint64_t frame = 150;
  auto add = [&](CdSectorKind kind, size_t count) {
    image += MakeCdSectors(kind, count, frame, random, 16);
    frame += count;
  };
  for (int i = 0; i < 2; ++i) {
    random.seed(8);
    add(CdSectorKind::kMode1, 150);
  }
  image[100 * kCdSectorBytes + 2351] ^= 1;
  for (int i = 0; i < 20; ++i) {
    add(CdSectorKind::kMode2Form1, 7);
    add(CdSectorKind::kMode2Form2, 1);
  }
  // Two notes, one for each ear.
  for (int32_t i = 0; i < 230 * 588; ++i) {
    for (int32_t period : {200, 317}) {
      int32_t sample = std::abs(i % period - period / 2) * 60 +
                       static_cast<int32_t>(random() % 8);
      image.push_back(static_cast<char>(sample & 0xFF));
      image.push_back(static_cast<char>(sample >> 8));
    }
  }
  return image;
}

}  // namespace refold
