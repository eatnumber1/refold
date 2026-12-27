// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_scanner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sector.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;

using Image = std::vector<uint8_t>;

uint8_t Bcd(size_t value) {
  return static_cast<uint8_t>(value / 10 << 4 | value % 10);
}

// The address of the sector at `position` of an image of a whole disc.
CdAddress InPlace(size_t position) {
  size_t frames = position + 150;
  return {Bcd(frames / 4500), Bcd(frames / 75 % 60), Bcd(frames % 75)};
}

// Appends a sector of made-up data and returns its bytes.
std::span<uint8_t, kCdSectorBytes> Append(Image &image, CdSectorKind kind,
                                          const CdAddress &address) {
  std::vector<uint8_t> payload(CdPayloadBytes(kind), 7);
  if (kind == CdSectorKind::kMode2) payload[0] = 8;
  if (kind == CdSectorKind::kMode2Form2 ||
      kind == CdSectorKind::kMode2Form2NoEdc) {
    payload[2] = 0x20;
  }
  image.resize(image.size() + kCdSectorBytes);
  std::span<uint8_t, kCdSectorBytes> sector =
      std::span(image).last<kCdSectorBytes>();
  EXPECT_THAT(RebuildCdSector(kind, address, payload, sector), IsOk());
  return sector;
}

absl::StatusOr<CdImageCounts> Scan(std::span<const uint8_t> image,
                                   size_t piece = 100'000) {
  CdImageScanner scanner(image.size());
  while (!image.empty()) {
    std::span<const uint8_t> part = image.first(std::min(piece, image.size()));
    RETURN_IF_ERROR(scanner.Update(part));
    image = image.subspan(part.size());
  }
  return scanner.Finish();
}

TEST(MayBeRawCdImageTest, GoesByTheSyncPatternOrTheName) {
  Image image;
  Append(image, CdSectorKind::kMode1, InPlace(0));
  EXPECT_TRUE(MayBeRawCdImage(image, 5, ""));

  std::array<uint8_t, 16> other{};
  EXPECT_FALSE(MayBeRawCdImage(other, 2352, "track.iso"));
  EXPECT_TRUE(MayBeRawCdImage(other, size_t{2352} * 10, "track.bin"));
  EXPECT_TRUE(MayBeRawCdImage(other, size_t{2448} * 10, "DISC.IMG"));
  EXPECT_FALSE(MayBeRawCdImage(other, 2353, "track.bin"));
  EXPECT_FALSE(MayBeRawCdImage({}, 0, "track.bin"));
}

TEST(CdImageScannerTest, CountsEachKindOfSector) {
  Image image;
  size_t position = 0;
  for (CdSectorKind kind :
       {CdSectorKind::kMode0, CdSectorKind::kMode1, CdSectorKind::kMode2,
        CdSectorKind::kMode2Form1, CdSectorKind::kMode2Form2,
        CdSectorKind::kMode2Form2NoEdc}) {
    Append(image, kind, InPlace(position++));
  }
  Append(image, CdSectorKind::kMode0, InPlace(position++))[100] = 1;
  Append(image, CdSectorKind::kMode2Form2, InPlace(position++))[2351] ^= 1;
  Append(image, CdSectorKind::kMode1, InPlace(position++))[15] = 9;

  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image));
  EXPECT_EQ(counts.stride, 2352);
  EXPECT_EQ(counts.sectors, 9);
  EXPECT_EQ(counts.trailing_bytes, 0);
  EXPECT_EQ(counts.audio_sectors, 0);
  EXPECT_EQ(counts.flac_bytes, 0);
  EXPECT_EQ(counts.mode0_sectors, 2);
  EXPECT_EQ(counts.mode0_not_zero, 1);
  EXPECT_EQ(counts.mode1.sectors, 1);
  EXPECT_EQ(counts.mode1.exact, 1);
  EXPECT_EQ(counts.form1.sectors, 1);
  EXPECT_EQ(counts.form1.exact, 1);
  EXPECT_EQ(counts.form2_sectors, 3);
  EXPECT_EQ(counts.form2_exact, 1);
  EXPECT_EQ(counts.form2_zero_edc, 1);
  EXPECT_EQ(counts.form2_wrong_edc, 1);
  EXPECT_EQ(counts.formless_sectors, 1);
  EXPECT_EQ(counts.unknown_mode_sectors, 1);
  EXPECT_EQ(counts.addresses_in_place, 9);
}

TEST(CdImageScannerTest, CountsTheFaultsOfASector) {
  Image image;
  Append(image, CdSectorKind::kMode1, InPlace(0));
  Append(image, CdSectorKind::kMode1, InPlace(1))[2351] ^= 1;
  Append(image, CdSectorKind::kMode1, InPlace(2))[2064] ^= 1;
  Append(image, CdSectorKind::kMode1, InPlace(3))[2070] ^= 1;
  Append(image, CdSectorKind::kMode2Form1, InPlace(4))[2351] ^= 1;

  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image));
  EXPECT_EQ(counts.mode1.sectors, 4);
  EXPECT_EQ(counts.mode1.exact, 1);
  EXPECT_EQ(counts.mode1.wrong_edc, 1);
  EXPECT_EQ(counts.mode1.wrong_ecc, 3);
  EXPECT_EQ(counts.mode1.wrong_edc_and_ecc, 1);
  EXPECT_EQ(counts.mode1.wrong_zeros, 1);
  EXPECT_EQ(counts.form1.sectors, 1);
  EXPECT_EQ(counts.form1.exact, 0);
  EXPECT_EQ(counts.form1.wrong_ecc, 1);
}

TEST(CdImageScannerTest, FollowsTheAddresses) {
  Image image;
  Append(image, CdSectorKind::kMode1, InPlace(0));
  // Two that keep the same distance, then one with another.
  Append(image, CdSectorKind::kMode1, InPlace(1001));
  Append(image, CdSectorKind::kMode1, InPlace(1002));
  Append(image, CdSectorKind::kMode1, InPlace(5000));
  Append(image, CdSectorKind::kMode1, {0x00, 0x02, 0x7A});
  Append(image, CdSectorKind::kMode1, {0x00, 0x60, 0x00});
  Append(image, CdSectorKind::kMode1, {0x00, 0x02, 0x75});

  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image));
  EXPECT_EQ(counts.addresses_in_place, 1);
  EXPECT_EQ(counts.addresses_elsewhere, 3);
  EXPECT_EQ(counts.addresses_not_bcd, 3);
  EXPECT_EQ(counts.address_jumps, 2);
}

TEST(CdImageScannerTest, MeasuresAudio) {
  Image silence(kCdSectorBytes * 100);
  ASSERT_OK_AND_ASSIGN(CdImageCounts silent, Scan(silence));
  EXPECT_EQ(silent.audio_sectors, 100);
  EXPECT_EQ(silent.silent_sectors, 100);
  EXPECT_GT(silent.flac_bytes, 0);
  EXPECT_LT(silent.flac_bytes, 1000);

  Image noise(silence.size());
  std::mt19937 random(1);
  std::ranges::generate(noise, [&] { return static_cast<uint8_t>(random()); });
  ASSERT_OK_AND_ASSIGN(CdImageCounts noisy, Scan(noise));
  EXPECT_EQ(noisy.audio_sectors, 100);
  EXPECT_EQ(noisy.silent_sectors, 0);
  EXPECT_GT(noisy.flac_bytes, noise.size());

  // Loud but smooth in 16-bit little-endian samples only.
  Image ramp;
  for (size_t i = 0; i < noise.size() / 4; ++i) {
    for (int channel = 0; channel < 2; ++channel) {
      ramp.push_back(static_cast<uint8_t>(i));
      ramp.push_back(static_cast<uint8_t>(i >> 8));
    }
  }
  ASSERT_OK_AND_ASSIGN(CdImageCounts smooth, Scan(ramp));
  EXPECT_LT(smooth.flac_bytes, ramp.size() / 20);
}

TEST(CdImageScannerTest, FindsSubchannelData) {
  for (size_t extra : {size_t{16}, size_t{96}}) {
    SCOPED_TRACE(extra);
    Image image;
    for (size_t i = 0; i < 3; ++i) {
      Append(image, CdSectorKind::kMode1, InPlace(i));
      image.resize(image.size() + extra, i == 1 ? 1 : 0);
    }
    ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image));
    EXPECT_EQ(counts.stride, 2352 + extra);
    EXPECT_EQ(counts.mode1.exact, 3);
    EXPECT_EQ(counts.empty_subchannels, 2);
  }
  // Without a data sector in front the size decides.
  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(Image(size_t{2448} * 5)));
  EXPECT_EQ(counts.stride, 2448);
  EXPECT_EQ(counts.audio_sectors, 5);
}

TEST(CdImageScannerTest, TheSizeOfThePiecesDoesNotMatter) {
  Image image;
  for (size_t i = 0; i < 4; ++i) {
    Append(image, CdSectorKind::kMode1, InPlace(i));
  }
  image.resize(image.size() + kCdSectorBytes + 10);
  for (size_t piece : {size_t{1}, size_t{2351}, size_t{2353}, image.size()}) {
    SCOPED_TRACE(piece);
    ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image, piece));
    EXPECT_EQ(counts.sectors, 5);
    EXPECT_EQ(counts.mode1.exact, 4);
    EXPECT_EQ(counts.audio_sectors, 1);
    EXPECT_EQ(counts.trailing_bytes, 10);
  }
}

TEST(CdImageScannerTest, ScansAFileShorterThanItsFront) {
  Image image;
  Append(image, CdSectorKind::kMode1, InPlace(0));
  ASSERT_OK_AND_ASSIGN(CdImageCounts one, Scan(image));
  EXPECT_EQ(one.sectors, 1);
  EXPECT_EQ(one.mode1.exact, 1);
  ASSERT_OK_AND_ASSIGN(CdImageCounts none, Scan({}));
  EXPECT_EQ(none.sectors, 0);
}

}  // namespace
}  // namespace refold
