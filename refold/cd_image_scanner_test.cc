// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_scanner.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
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
  CdImageScanner scanner;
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
  EXPECT_TRUE(MayBeRawCdImage(other, size_t{2352} * 10, "DISC.IMG"));
  EXPECT_FALSE(MayBeRawCdImage(other, 2353, "track.bin"));
  // Sectors of 2048 bytes that are also whole ones of 2368.
  EXPECT_FALSE(MayBeRawCdImage(other, size_t{2048} * 37, "disc.img"));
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

  // Smooth in 16-bit little-endian samples only.
  Image ramp;
  for (size_t i = 0; i < noise.size() / 4; ++i) {
    for (int channel = 0; channel < 2; ++channel) {
      ramp.push_back(static_cast<uint8_t>(i));
      ramp.push_back(static_cast<uint8_t>(i >> 8));
    }
  }
  ASSERT_OK_AND_ASSIGN(CdImageCounts smooth, Scan(ramp));
  EXPECT_LT(smooth.flac_bytes, ramp.size() / 20);
  EXPECT_EQ(smooth.big_endian_sectors, 0);

  Image swapped = ramp;
  for (size_t i = 0; i < swapped.size(); i += 2) {
    std::swap(swapped[i], swapped[i + 1]);
  }
  ASSERT_OK_AND_ASSIGN(CdImageCounts big_endian, Scan(swapped));
  EXPECT_EQ(big_endian.big_endian_sectors, 100);
}

TEST(CdImageScannerTest, FindsSubchannelData) {
  for (size_t extra : {size_t{16}, size_t{96}}) {
    SCOPED_TRACE(extra);
    // As many sectors as make the size one of whole 2352-byte sectors too,
    // the last one of audio.
    Image image;
    for (size_t i = 0; i < 147; ++i) {
      if (i < 146) {
        Append(image, CdSectorKind::kMode1, InPlace(i));
      } else {
        image.resize(image.size() + kCdSectorBytes);
      }
      image.resize(image.size() + extra, i < 145 ? 1 : 0);
    }
    ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image));
    EXPECT_EQ(counts.stride, 2352 + extra);
    EXPECT_EQ(counts.mode1.exact, 146);
    EXPECT_EQ(counts.audio_sectors, 1);
    EXPECT_EQ(counts.addresses_in_place, 146);
    EXPECT_EQ(counts.empty_subchannels, 2);
  }
}

// Data, audio that is not silent, and data again, `extra` bytes after each.
Image MixedMode(size_t extra) {
  std::mt19937 random(1);
  Image image;
  for (size_t i = 0; i < 30; ++i) {
    if (i < 10 || i >= 20) {
      Append(image, CdSectorKind::kMode1, InPlace(i));
    } else {
      for (size_t j = 0; j < kCdSectorBytes; ++j) {
        image.push_back(static_cast<uint8_t>(random() % 8));
      }
    }
    image.resize(image.size() + extra, 0xAA);
  }
  return image;
}

TEST(CdImageScannerTest, GoesOnAfterTheAudioOfAMixedDisc) {
  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(MixedMode(0)));
  EXPECT_EQ(counts.audio_sectors, 10);
  EXPECT_EQ(counts.mode1.exact, 20);
  EXPECT_EQ(counts.addresses_in_place, 20);
  EXPECT_EQ(counts.address_jumps, 0);

  // Only the audio is in the FLAC stream, not the subchannel data.
  ASSERT_OK_AND_ASSIGN(CdImageCounts with_subchannel, Scan(MixedMode(96)));
  EXPECT_EQ(with_subchannel.flac_bytes, counts.flac_bytes);
  Image audio = MixedMode(0);
  ASSERT_OK_AND_ASSIGN(
      CdImageCounts alone,
      Scan(std::span(audio).subspan(10 * kCdSectorBytes, 10 * kCdSectorBytes)));
  EXPECT_EQ(alone.flac_bytes, counts.flac_bytes);
}

TEST(CdImageCountsTest, AddsEachField) {
  // Every field is a uint64_t, so each can get a value of its own.
  constexpr size_t kFields = sizeof(CdImageCounts) / sizeof(uint64_t);
  std::array<uint64_t, kFields> numbers{};
  absl::c_iota(numbers, 1);
  CdImageCounts counts = std::bit_cast<CdImageCounts>(numbers);
  CdImageCounts sum = counts;
  sum += counts;
  std::array<uint64_t, kFields> sums =
      std::bit_cast<std::array<uint64_t, kFields>>(sum);
  EXPECT_EQ(sum.stride, counts.stride);
  for (size_t i = 1; i < kFields; ++i) EXPECT_EQ(sums[i], 2 * numbers[i]) << i;

  CdImageCounts total;
  total += counts;
  EXPECT_EQ(total, counts);
  total += CdImageCounts();
  EXPECT_EQ(total, counts);

  counts.stride += 96;
  sum += counts;
  EXPECT_EQ(sum.stride, 0);
}

TEST(CdImageScannerTest, CanBeMoved) {
  Image image = MixedMode(0);
  std::span<const uint8_t> bytes = image;
  ASSERT_OK_AND_ASSIGN(CdImageCounts whole, Scan(image));
  std::optional<CdImageScanner> first(std::in_place);
  ASSERT_THAT(first->Update(bytes.first(15 * kCdSectorBytes)), IsOk());
  CdImageScanner second = *std::move(first);
  first.reset();
  ASSERT_THAT(second.Update(bytes.subspan(15 * kCdSectorBytes)), IsOk());
  ASSERT_OK_AND_ASSIGN(CdImageCounts counts, second.Finish());
  EXPECT_EQ(counts, whole);
}

TEST(CdImageScannerTest, TheSizeOfThePiecesDoesNotMatter) {
  for (size_t extra : {size_t{0}, size_t{16}, size_t{96}}) {
    Image image = MixedMode(extra);
    image.resize(image.size() + 10);
    ASSERT_OK_AND_ASSIGN(CdImageCounts whole, Scan(image, image.size()));
    EXPECT_EQ(whole.sectors, 30);
    EXPECT_EQ(whole.trailing_bytes, 10);
    for (size_t piece : {size_t{1}, size_t{2351}, size_t{2353}}) {
      SCOPED_TRACE(piece);
      ASSERT_OK_AND_ASSIGN(CdImageCounts counts, Scan(image, piece));
      EXPECT_EQ(counts, whole);
    }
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
