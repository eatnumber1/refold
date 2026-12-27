// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/subchannel_predictor.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/escaping.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/sdk.h"

namespace refold {
namespace {

void PutCrc(std::span<uint8_t, 12> q) {
  uint32_t crc = 0;
  for (uint8_t byte : q.first<10>()) {
    crc ^= uint32_t{byte} << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc << 1 ^ ((crc & 0x8000) != 0 ? 0x1021U : 0U)) & 0xFFFF;
    }
  }
  q[10] = static_cast<uint8_t>(~crc >> 8);
  q[11] = static_cast<uint8_t>(~crc);
}

uint8_t Byte(std::mt19937 &random) { return static_cast<uint8_t>(random()); }

// Minute, second and sector, often next to where one of them begins again, and
// sometimes no time at all.
void PutTime(std::mt19937 &random, std::span<uint8_t, 3> out) {
  // The last two of each are none.
  constexpr std::array<uint8_t, 9> kMinutes = {0x00, 0x01, 0x09, 0x73, 0x79,
                                               0x80, 0x99, 0x0A, 0x9A};
  constexpr std::array<uint8_t, 7> kSeconds = {0x00, 0x01, 0x09, 0x30,
                                               0x59, 0x0A, 0x60};
  constexpr std::array<uint8_t, 7> kSectors = {0x00, 0x01, 0x09, 0x40,
                                               0x74, 0x0A, 0x75};
  size_t left_out = random() % 8 != 0 ? 2 : 0;
  out[0] = kMinutes[random() % (kMinutes.size() - left_out)];
  out[1] = kSeconds[random() % (kSeconds.size() - left_out)];
  out[2] = kSectors[random() % (kSectors.size() - left_out)];
}

// What version 1 of the format in subchannel_codec.h predicts, over sectors
// that use each rule. Stored files are of no use without the same predictions,
// so another hash means another version, and the old rules stay for the old
// one.
TEST(SubchannelPredictorTest, Version1PredictsTheSameForever) {
  std::mt19937 random(10);
  SubchannelPredictor predictor;
  std::vector<uint8_t> all;
  for (int i = 0; i < 20'000; ++i) {
    std::array<SubchannelSector, kSubchannelKinds> predicted;
    for (size_t kind = 0; kind < kSubchannelKinds; ++kind) {
      predicted[kind] = predictor.Predict(static_cast<SubchannelKind>(kind));
      all.insert(all.end(), predicted[kind].begin(), predicted[kind].end());
    }

    // Often the sector is as predicted, so that places grow old.
    SubchannelSector sector = predicted[random() % kSubchannelKinds];
    std::span<uint8_t, 12> q = std::span(sector).subspan<12, 12>();
    if (random() % 4 == 0) {
      for (uint8_t &byte : std::span(sector).first<12>()) {
        byte = random() % 2 == 0 ? 0xFF : Byte(random);
      }
    }
    if (random() % 8 == 0) {
      for (uint8_t &byte : q) byte = Byte(random);
      // The kind is in the low bits.
      q[0] = static_cast<uint8_t>((q[0] & 0xF0) | random() % 6);
      if (random() % 2 == 0) q[2] = 0;
      if ((q[0] & 0x0E) != 2) {
        PutTime(random, q.subspan<3, 3>());
        PutTime(random, q.subspan<7, 3>());
      }
      if (random() % 4 != 0) PutCrc(q);
    }
    predictor.Update(sector);
  }
  Sha256Digest hash = Sha256Of(all);
  EXPECT_EQ(absl::BytesToHexString(std::string_view(
                reinterpret_cast<const char *>(hash.data()), hash.size())),
            "36794b1b371ce42ba8e400e32d158998a1cf47018b1f29045435b97d1ddcd712");
}

}  // namespace
}  // namespace refold
