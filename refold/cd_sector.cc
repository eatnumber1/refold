// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_sector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"

namespace refold {
namespace {

constexpr size_t kAddress = 12;
constexpr size_t kMode = 15;
constexpr size_t kHeaderEnd = 16;
constexpr size_t kEdcBytes = 4;

// Mode 1: the data, the EDC and 8 zeros, then the ECC.
constexpr size_t kMode1Edc = 2064;
constexpr size_t kMode1Zeros = 2068;
// Mode 2 with a form: two copies of a subheader, the data and the EDC, and in
// form 1 the ECC. The payload has the second copy.
constexpr size_t kSubheaderBytes = 4;
constexpr size_t kSubheaderCopy = kHeaderEnd + kSubheaderBytes;
constexpr size_t kForm1Edc = 2072;
constexpr size_t kForm2Edc = 2348;
// The bit of the subheader's third byte that says form 2.
constexpr size_t kSubmode = kHeaderEnd + 2;
constexpr uint8_t kForm2Bit = 0x20;

constexpr size_t kParityP = 2076;
constexpr size_t kParityQ = 2248;

using MutableSector = std::span<uint8_t, kCdSectorBytes>;

// x^32 + x^31 + x^16 + x^15 + x^4 + x^3 + x + 1 (ECMA-130, section 14.3), with
// the bits in the order that they are sent.
constexpr uint32_t kEdcPolynomial = 0xD8018001;

consteval std::array<uint32_t, 256> EdcTable() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < table.size(); ++i) {
    uint32_t value = i;
    for (int bit = 0; bit < 8; ++bit) {
      value = value >> 1 ^ ((value & 1) != 0 ? kEdcPolynomial : 0);
    }
    table[i] = value;
  }
  return table;
}

std::array<uint8_t, kEdcBytes> EdcBytes(std::span<const uint8_t> data) {
  uint32_t edc = CdEdc(data);
  return {static_cast<uint8_t>(edc), static_cast<uint8_t>(edc >> 8),
          static_cast<uint8_t>(edc >> 16), static_cast<uint8_t>(edc >> 24)};
}

// Times x, in the field that the ECC computes in: GF(2^8) modulo
// x^8 + x^4 + x^3 + x^2 + 1 (ECMA-130, annex A).
constexpr uint8_t TimesX(uint8_t value) {
  return static_cast<uint8_t>(value << 1 ^ (value >> 7) * 0x1D);
}

consteval std::array<uint8_t, 256> OverXPlus1Table() {
  std::array<uint8_t, 256> table{};
  for (unsigned i = 0; i < table.size(); ++i) {
    uint8_t value = static_cast<uint8_t>(i);
    table[TimesX(value) ^ value] = value;
  }
  return table;
}

// One of the two Reed-Solomon codes. Both read the sector from its header on as
// 16-bit words and code the low bytes and the high bytes apart, so a codeword
// here is one of bytes, `kWords` / 2 of them for each half of the words.
template <size_t kCodewords, size_t kLength>
struct Parity {
  // Where the byte of each codeword is, for each place in it, from the header.
  std::array<std::array<uint16_t, kCodewords>, kLength> offsets;

  // The two parity bytes of each codeword: first one of each, then the other.
  // They make the sum of the codeword's bytes zero, and also the sum of its
  // bytes times x^i, where i counts from its end.
  std::array<uint8_t, 2 * kCodewords> Of(
      std::span<const uint8_t> from_header) const {
    static constexpr std::array<uint8_t, 256> kOverXPlus1 = OverXPlus1Table();
    std::array<uint8_t, kCodewords> sum{};
    std::array<uint8_t, kCodewords> weighted{};
    for (const std::array<uint16_t, kCodewords> &row : offsets) {
      for (size_t i = 0; i < kCodewords; ++i) {
        uint8_t byte = from_header[row[i]];
        sum[i] ^= byte;
        weighted[i] = TimesX(weighted[i] ^ byte);
      }
    }
    std::array<uint8_t, 2 * kCodewords> parity;
    for (size_t i = 0; i < kCodewords; ++i) {
      parity[i] = kOverXPlus1[TimesX(weighted[i]) ^ sum[i]];
      parity[kCodewords + i] = parity[i] ^ sum[i];
    }
    return parity;
  }
};

// P: the 43 columns of 24 rows of 43 words.
consteval Parity<86, 24> ParityP() {
  Parity<86, 24> parity{};
  for (size_t place = 0; place < 24; ++place) {
    for (size_t i = 0; i < 86; ++i) {
      parity.offsets[place][i] = static_cast<uint16_t>(place * 86 + i);
    }
  }
  return parity;
}

// Q: the 26 diagonals of those rows and the two of P: 44 words on each time.
consteval Parity<52, 43> ParityQ() {
  Parity<52, 43> parity{};
  for (size_t place = 0; place < 43; ++place) {
    for (size_t i = 0; i < 52; ++i) {
      size_t word = (i / 2 * 43 + place * 44) % (size_t{26} * 43);
      parity.offsets[place][i] = static_cast<uint16_t>(2 * word + i % 2);
    }
  }
  return parity;
}

constexpr Parity<86, 24> kP = ParityP();
constexpr Parity<52, 43> kQ = ParityQ();

// The ECC of mode 2 is computed as if the header were zero, so that it does not
// change when the sector is moved.
void ClearHeader(MutableSector sector) {
  absl::c_fill(sector.subspan<kAddress, 4>(), uint8_t{0});
}

bool EccMatches(CdSector sector) {
  std::span<const uint8_t> from_header = sector.subspan<kAddress>();
  return absl::c_equal(kP.Of(from_header),
                       sector.subspan<kParityP, kParityQ - kParityP>()) &&
         absl::c_equal(kQ.Of(from_header), sector.subspan<kParityQ>());
}

bool EccMatchesWithoutHeader(CdSector sector) {
  std::array<uint8_t, kCdSectorBytes> copy;
  absl::c_copy(sector, copy.begin());
  ClearHeader(copy);
  return EccMatches(copy);
}

void WriteEcc(MutableSector sector) {
  std::span<const uint8_t> from_header = sector.subspan<kAddress>();
  absl::c_copy(kP.Of(from_header), sector.subspan<kParityP>().begin());
  absl::c_copy(kQ.Of(from_header), sector.subspan<kParityQ>().begin());
}

bool AllZero(std::span<const uint8_t> bytes) {
  return absl::c_all_of(bytes, [](uint8_t byte) { return byte == 0; });
}

// Whether the EDC at `edc` is that of the bytes from `begin` to it.
bool EdcMatches(CdSector sector, size_t begin, size_t edc) {
  return absl::c_equal(EdcBytes(sector.subspan(begin, edc - begin)),
                       sector.subspan(edc, kEdcBytes));
}

CdSectorKind ClaimedMode2(CdSector sector) {
  if (!absl::c_equal(sector.subspan<kHeaderEnd, kSubheaderBytes>(),
                     sector.subspan<kSubheaderCopy, kSubheaderBytes>())) {
    return CdSectorKind::kMode2;
  }
  return (sector[kSubmode] & kForm2Bit) != 0 ? CdSectorKind::kMode2Form2
                                             : CdSectorKind::kMode2Form1;
}

// Where the payload is in a sector.
struct Extent {
  size_t offset;
  size_t size;
};

Extent PayloadExtent(CdSectorKind kind) {
  switch (kind) {
    case CdSectorKind::kRaw:
      return {.offset = 0, .size = kCdSectorBytes};
    case CdSectorKind::kMode0:
      return {.offset = kHeaderEnd, .size = 0};
    case CdSectorKind::kMode1:
      return {.offset = kHeaderEnd, .size = kMode1Edc - kHeaderEnd};
    case CdSectorKind::kMode2:
      return {.offset = kHeaderEnd, .size = kCdSectorBytes - kHeaderEnd};
    case CdSectorKind::kMode2Form1:
      return {.offset = kSubheaderCopy, .size = kForm1Edc - kSubheaderCopy};
    case CdSectorKind::kMode2Form2:
    case CdSectorKind::kMode2Form2NoEdc:
      return {.offset = kSubheaderCopy, .size = kForm2Edc - kSubheaderCopy};
  }
}

uint8_t ModeOf(CdSectorKind kind) {
  switch (kind) {
    case CdSectorKind::kRaw:
    case CdSectorKind::kMode0:
      return 0;
    case CdSectorKind::kMode1:
      return 1;
    case CdSectorKind::kMode2:
    case CdSectorKind::kMode2Form1:
    case CdSectorKind::kMode2Form2:
    case CdSectorKind::kMode2Form2NoEdc:
      return 2;
  }
}

}  // namespace

uint32_t CdEdc(std::span<const uint8_t> data) {
  static constexpr std::array<uint32_t, 256> kTable = EdcTable();
  uint32_t edc = 0;
  for (uint8_t byte : data) edc = edc >> 8 ^ kTable[(edc ^ byte) & 0xFF];
  return edc;
}

CdSectorCheck CheckCdSector(CdSector sector) {
  if (!absl::c_equal(sector.first<kCdSync.size()>(), kCdSync)) return {};
  CdSectorCheck check{.has_sync = true};
  switch (sector[kMode]) {
    case 0:
      check.claimed = CdSectorKind::kMode0;
      check.zeros_ok = AllZero(sector.subspan<kHeaderEnd>());
      return check;
    case 1:
      check.claimed = CdSectorKind::kMode1;
      check.edc_ok = EdcMatches(sector, 0, kMode1Edc);
      check.zeros_ok =
          AllZero(sector.subspan<kMode1Zeros, kParityP - kMode1Zeros>());
      check.ecc_ok = EccMatches(sector);
      return check;
    case 2:
      check.claimed = ClaimedMode2(sector);
      if (check.claimed == CdSectorKind::kMode2Form1) {
        check.edc_ok = EdcMatches(sector, kHeaderEnd, kForm1Edc);
        check.ecc_ok = EccMatchesWithoutHeader(sector);
      } else if (check.claimed == CdSectorKind::kMode2Form2) {
        check.edc_ok = EdcMatches(sector, kHeaderEnd, kForm2Edc);
      }
      return check;
    default:
      return check;
  }
}

CdSectorKind KindOfCdSector(CdSector sector) {
  CdSectorCheck check = CheckCdSector(sector);
  if (check.edc_ok && check.zeros_ok && check.ecc_ok) return check.claimed;
  switch (check.claimed) {
    case CdSectorKind::kMode2Form2:
      return AllZero(sector.subspan<kForm2Edc>())
                 ? CdSectorKind::kMode2Form2NoEdc
                 : CdSectorKind::kMode2;
    case CdSectorKind::kMode2Form1:
      return CdSectorKind::kMode2;
    case CdSectorKind::kRaw:
    case CdSectorKind::kMode0:
    case CdSectorKind::kMode1:
    case CdSectorKind::kMode2:
    case CdSectorKind::kMode2Form2NoEdc:
      return CdSectorKind::kRaw;
  }
}

CdAddress CdAddressOf(CdSector sector) {
  return {sector[kAddress], sector[kAddress + 1], sector[kAddress + 2]};
}

std::span<const uint8_t> CdPayloadOf(CdSectorKind kind, CdSector sector) {
  Extent extent = PayloadExtent(kind);
  return sector.subspan(extent.offset, extent.size);
}

size_t CdPayloadBytes(CdSectorKind kind) { return PayloadExtent(kind).size; }

absl::Status RebuildCdSector(CdSectorKind kind, const CdAddress &address,
                             std::span<const uint8_t> payload,
                             MutableSector sector) {
  Extent extent = PayloadExtent(kind);
  if (payload.size() != extent.size) {
    return absl::InvalidArgumentError(
        absl::StrCat("The payload of a CD sector has ", payload.size(),
                     " bytes instead of ", extent.size));
  }
  if (kind == CdSectorKind::kRaw) {
    absl::c_copy(payload, sector.begin());
    return absl::OkStatus();
  }

  absl::c_fill(sector, uint8_t{0});
  absl::c_copy(payload, sector.subspan(extent.offset).begin());
  if (kind == CdSectorKind::kMode2Form1 || kind == CdSectorKind::kMode2Form2 ||
      kind == CdSectorKind::kMode2Form2NoEdc) {
    absl::c_copy(payload.first<kSubheaderBytes>(),
                 sector.subspan<kHeaderEnd>().begin());
  }
  // The header is still zero, as the ECC of form 1 needs it.
  if (kind == CdSectorKind::kMode2Form1) {
    absl::c_copy(EdcBytes(sector.subspan<kHeaderEnd, kForm1Edc - kHeaderEnd>()),
                 sector.subspan<kForm1Edc>().begin());
    WriteEcc(sector);
  }
  if (kind == CdSectorKind::kMode2Form2) {
    absl::c_copy(EdcBytes(sector.subspan<kHeaderEnd, kForm2Edc - kHeaderEnd>()),
                 sector.subspan<kForm2Edc>().begin());
  }

  absl::c_copy(kCdSync, sector.begin());
  absl::c_copy(address, sector.subspan<kAddress>().begin());
  sector[kMode] = ModeOf(kind);
  if (kind == CdSectorKind::kMode1) {
    absl::c_copy(EdcBytes(sector.first<kMode1Edc>()),
                 sector.subspan<kMode1Edc>().begin());
    WriteEcc(sector);
  }
  return absl::OkStatus();
}

}  // namespace refold
