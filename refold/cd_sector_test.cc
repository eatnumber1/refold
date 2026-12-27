// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_sector.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_codes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::ElementsAreArray;
using ::testing::SizeIs;

using Bytes = std::array<uint8_t, kCdSectorBytes>;

constexpr CdAddress kSomeAddress = {0x12, 0x34, 0x56};

// Every kind with a header.
constexpr CdSectorKind kDataKinds[] = {
    CdSectorKind::kMode0,      CdSectorKind::kMode1,
    CdSectorKind::kMode2,      CdSectorKind::kMode2Form1,
    CdSectorKind::kMode2Form2, CdSectorKind::kMode2Form2NoEdc};

// Random data for a sector of `kind`, with a subheader that says so.
std::vector<uint8_t> Payload(CdSectorKind kind) {
  std::mt19937 random(1);
  std::vector<uint8_t> payload(CdPayloadBytes(kind));
  std::ranges::generate(payload,
                        [&] { return static_cast<uint8_t>(random()); });
  if (kind == CdSectorKind::kMode2Form1) payload[2] = 0x08;
  if (kind == CdSectorKind::kMode2Form2 ||
      kind == CdSectorKind::kMode2Form2NoEdc) {
    payload[2] = 0x20;
  }
  return payload;
}

Bytes Sector(CdSectorKind kind) {
  Bytes sector{};
  EXPECT_THAT(RebuildCdSector(kind, kSomeAddress, Payload(kind), sector),
              IsOk());
  return sector;
}

// Takes the sector apart and builds it again.
Bytes RoundTrip(const Bytes &sector) {
  CdSectorKind kind = KindOfCdSector(sector);
  Bytes rebuilt{};
  EXPECT_THAT(RebuildCdSector(kind, CdAddressOf(sector),
                              CdPayloadOf(kind, sector), rebuilt),
              IsOk());
  return rebuilt;
}

// A product in the field of the ECC, one bit at a time.
uint8_t Times(uint8_t a, uint8_t b) {
  unsigned product = 0;
  for (unsigned bit = 0; bit < 8; ++bit) {
    if ((b >> bit & 1) != 0) product ^= static_cast<unsigned>(a) << bit;
  }
  for (unsigned bit = 15; bit >= 8; --bit) {
    if ((product >> bit & 1) != 0) product ^= 0x11DU << (bit - 8);
  }
  return static_cast<uint8_t>(product);
}

// The two sums that ECMA-130, annex A, makes zero for each codeword.
std::array<uint8_t, 2> Syndromes(std::span<const uint8_t> codeword) {
  uint8_t sum = 0;
  uint8_t weighted = 0;
  uint8_t weight = 1;
  for (size_t i = codeword.size(); i > 0; --i) {
    sum ^= codeword[i - 1];
    weighted ^= Times(weight, codeword[i - 1]);
    weight = Times(weight, 2);
  }
  return {sum, weighted};
}

// Checks both codes of the sector by their definition in the annex: the words
// from the header on, numbered, and the numbers that make up each codeword.
void ExpectEccByDefinition(const Bytes &sector) {
  for (size_t half = 0; half < 2; ++half) {
    auto byte = [&](size_t word) { return sector[12 + 2 * word + half]; };
    for (size_t column = 0; column < 43; ++column) {
      std::vector<uint8_t> codeword;
      for (size_t row = 0; row < 26; ++row) {
        codeword.push_back(byte(43 * row + column));
      }
      EXPECT_THAT(Syndromes(codeword), Each(0)) << "P " << column;
    }
    for (size_t diagonal = 0; diagonal < 26; ++diagonal) {
      std::vector<uint8_t> codeword;
      for (size_t place = 0; place < 43; ++place) {
        codeword.push_back(byte((44 * place + 43 * diagonal) % 1118));
      }
      codeword.push_back(byte(1118 + diagonal));
      codeword.push_back(byte(1118 + 26 + diagonal));
      EXPECT_THAT(Syndromes(codeword), Each(0)) << "Q " << diagonal;
    }
  }
}

TEST(CdEdcTest, HasTheCheckValueOfTheCatalogueOfCrcs) {
  // CRC-32/CD-ROM-EDC of https://reveng.sourceforge.io/crc-catalogue/all.htm.
  EXPECT_EQ(CdEdc(bedrock::BlobOf(std::string_view("123456789"))), 0x6EC2EDC4);
}

TEST(CdSectorTest, Mode1HasTheLayoutOfTheStandard) {
  Bytes sector = Sector(CdSectorKind::kMode1);
  std::span<const uint8_t> bytes = sector;
  EXPECT_THAT(bytes.first(12), ElementsAreArray(kCdSync));
  EXPECT_THAT(bytes.subspan(12, 4), ElementsAreArray({0x12, 0x34, 0x56, 1}));
  EXPECT_THAT(bytes.subspan(16, 2048),
              ElementsAreArray(Payload(CdSectorKind::kMode1)));
  // A CRC that is sent after its data makes the CRC of both zero.
  EXPECT_EQ(CdEdc(bytes.first(2068)), 0);
  EXPECT_THAT(bytes.subspan(2068, 8), Each(0));
  ExpectEccByDefinition(sector);
}

TEST(CdSectorTest, Form1HasItsEccOverAZeroHeader) {
  Bytes sector = Sector(CdSectorKind::kMode2Form1);
  std::span<const uint8_t> bytes = sector;
  std::vector<uint8_t> payload = Payload(CdSectorKind::kMode2Form1);
  EXPECT_THAT(bytes.first(12), ElementsAreArray(kCdSync));
  EXPECT_THAT(bytes.subspan(12, 4), ElementsAreArray({0x12, 0x34, 0x56, 2}));
  EXPECT_THAT(bytes.subspan(16, 4),
              ElementsAreArray(std::span(payload).first(4)));
  EXPECT_THAT(bytes.subspan(20, 2052), ElementsAreArray(payload));
  EXPECT_EQ(CdEdc(bytes.subspan(16, 2060)), 0);
  absl::c_fill(std::span(sector).subspan(12, 4), uint8_t{0});
  ExpectEccByDefinition(sector);
}

TEST(CdSectorTest, Form2HasAnEdcOrZeros) {
  std::vector<uint8_t> payload = Payload(CdSectorKind::kMode2Form2);
  Bytes with = Sector(CdSectorKind::kMode2Form2);
  EXPECT_THAT(std::span(with).subspan(20, 2328), ElementsAreArray(payload));
  EXPECT_EQ(CdEdc(std::span(with).subspan(16)), 0);
  Bytes without = Sector(CdSectorKind::kMode2Form2NoEdc);
  EXPECT_THAT(std::span(without).first(2348),
              ElementsAreArray(std::span(with).first(2348)));
  EXPECT_THAT(std::span(without).subspan(2348), Each(0));
}

TEST(CdSectorTest, EachKindIsRecognisedAndRebuilt) {
  for (CdSectorKind kind : kDataKinds) {
    SCOPED_TRACE(static_cast<int>(kind));
    Bytes sector = Sector(kind);
    EXPECT_EQ(KindOfCdSector(sector), kind);
    EXPECT_EQ(CdAddressOf(sector), kSomeAddress);
    EXPECT_THAT(CdPayloadOf(kind, sector), ElementsAreArray(Payload(kind)));
    EXPECT_EQ(RoundTrip(sector), sector);
  }
}

TEST(CdSectorTest, ASectorWithoutSyncIsRaw) {
  Bytes sector{};
  EXPECT_FALSE(CheckCdSector(sector).has_sync);
  EXPECT_EQ(KindOfCdSector(sector), CdSectorKind::kRaw);
  sector = Sector(CdSectorKind::kMode1);
  sector[11] = 1;
  EXPECT_EQ(KindOfCdSector(sector), CdSectorKind::kRaw);
  EXPECT_EQ(RoundTrip(sector), sector);
}

TEST(CdSectorTest, AnUnknownModeIsRaw) {
  Bytes sector = Sector(CdSectorKind::kMode1);
  sector[15] = 3;
  EXPECT_TRUE(CheckCdSector(sector).has_sync);
  EXPECT_EQ(CheckCdSector(sector).claimed, CdSectorKind::kRaw);
  EXPECT_EQ(KindOfCdSector(sector), CdSectorKind::kRaw);
}

TEST(CdSectorTest, EveryDamagedByteSurvives) {
  for (CdSectorKind kind : kDataKinds) {
    SCOPED_TRACE(static_cast<int>(kind));
    Bytes sector = Sector(kind);
    for (uint8_t &byte : sector) {
      byte ^= 0x10;
      EXPECT_EQ(RoundTrip(sector), sector) << &byte - sector.data();
      byte ^= 0x10;
    }
  }
}

TEST(CdSectorTest, TheCheckNamesTheBrokenRule) {
  // Wrong parity alone.
  Bytes sector = Sector(CdSectorKind::kMode1);
  sector[2351] ^= 1;
  CdSectorCheck check = CheckCdSector(sector);
  EXPECT_EQ(check.claimed, CdSectorKind::kMode1);
  EXPECT_TRUE(check.edc_ok);
  EXPECT_TRUE(check.zeros_ok);
  EXPECT_FALSE(check.ecc_ok);

  // The ECC also covers the EDC, and the zeros after it.
  sector = Sector(CdSectorKind::kMode1);
  sector[2064] ^= 1;
  check = CheckCdSector(sector);
  EXPECT_FALSE(check.edc_ok);
  EXPECT_TRUE(check.zeros_ok);
  EXPECT_FALSE(check.ecc_ok);
  sector = Sector(CdSectorKind::kMode1);
  sector[2070] ^= 1;
  check = CheckCdSector(sector);
  EXPECT_TRUE(check.edc_ok);
  EXPECT_FALSE(check.zeros_ok);
  EXPECT_FALSE(check.ecc_ok);

  // The header of form 1 is in neither.
  sector = Sector(CdSectorKind::kMode2Form1);
  sector[12] ^= 1;
  check = CheckCdSector(sector);
  EXPECT_TRUE(check.edc_ok);
  EXPECT_TRUE(check.ecc_ok);

  // A form 2 sector without an EDC claims no more than form 2.
  check = CheckCdSector(Sector(CdSectorKind::kMode2Form2NoEdc));
  EXPECT_EQ(check.claimed, CdSectorKind::kMode2Form2);
  EXPECT_FALSE(check.edc_ok);

  sector = Sector(CdSectorKind::kMode0);
  sector[2351] = 1;
  EXPECT_FALSE(CheckCdSector(sector).zeros_ok);
}

TEST(CdSectorTest, SubheadersThatDifferHaveNoForm) {
  Bytes sector = Sector(CdSectorKind::kMode2Form1);
  sector[16] ^= 1;
  EXPECT_EQ(CheckCdSector(sector).claimed, CdSectorKind::kMode2);
  EXPECT_EQ(KindOfCdSector(sector), CdSectorKind::kMode2);
}

TEST(CdSectorTest, APayloadOfTheWrongSizeIsRefused) {
  Bytes sector{};
  EXPECT_THAT(RebuildCdSector(CdSectorKind::kMode1, kSomeAddress,
                              std::vector<uint8_t>(2047), sector),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CdSectorTest, PayloadsAreAsLongAsTheUserData) {
  Bytes sector{};
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kRaw, sector), SizeIs(2352));
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kMode0, sector), SizeIs(0));
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kMode1, sector), SizeIs(2048));
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kMode2, sector), SizeIs(2336));
  // With one copy of the subheader.
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kMode2Form1, sector), SizeIs(2052));
  EXPECT_THAT(CdPayloadOf(CdSectorKind::kMode2Form2, sector), SizeIs(2328));
}

}  // namespace
}  // namespace refold
