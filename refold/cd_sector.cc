// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_sector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "refold/cd_codes.h"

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

constexpr size_t kEccAt = 2076;

using MutableSector = std::span<uint8_t, kCdSectorBytes>;

std::array<uint8_t, kEdcBytes> EdcBytes(std::span<const uint8_t> data) {
  uint32_t edc = CdEdc(data);
  return {static_cast<uint8_t>(edc), static_cast<uint8_t>(edc >> 8),
          static_cast<uint8_t>(edc >> 16), static_cast<uint8_t>(edc >> 24)};
}

// The ECC of mode 2 is computed as if the header were zero, so that it does not
// change when the sector is moved.
std::array<uint8_t, kCdEccInput> WithoutHeader(CdSector sector) {
  std::array<uint8_t, kCdEccInput> from_header{};
  absl::c_copy(sector.subspan<kHeaderEnd, kEccAt - kHeaderEnd>(),
               std::span(from_header).subspan<kHeaderEnd - kAddress>().begin());
  return from_header;
}

bool EccMatches(CdSector sector) {
  return absl::c_equal(CdEcc(sector.subspan<kAddress, kCdEccInput>()),
                       sector.subspan<kEccAt>());
}

bool EccMatchesWithoutHeader(CdSector sector) {
  return absl::c_equal(CdEcc(WithoutHeader(sector)), sector.subspan<kEccAt>());
}

void WriteEcc(MutableSector sector) {
  absl::c_copy(CdEcc(sector.subspan<kAddress, kCdEccInput>()),
               sector.subspan<kEccAt>().begin());
}

// Looks at every byte: to stop at the first would be a path for each in the
// proof.
bool AllZero(std::span<const uint8_t> bytes) {
  return absl::c_accumulate(bytes, uint8_t{0}, std::bit_or<uint8_t>()) == 0;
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
          AllZero(sector.subspan<kMode1Zeros, kEccAt - kMode1Zeros>());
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
