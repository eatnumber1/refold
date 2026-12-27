// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The raw 2352-byte sector of a CD, as ECMA-130 and, for the forms of mode 2,
// the CD-ROM XA specification lay it out. All of a data sector but its address
// and its payload follows from those two, so only they need to be stored. The
// payload of a sector that breaks a rule of its kind has the broken part too.
#ifndef REFOLD_CD_SECTOR_H_
#define REFOLD_CD_SECTOR_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/status.h"

namespace refold {

inline constexpr size_t kCdSectorBytes = 2352;
// 12 bytes that begin each data sector.
inline constexpr std::array<uint8_t, 12> kCdSync = {
    0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};

using CdSector = std::span<const uint8_t, kCdSectorBytes>;
// Minute, second and frame as the header has them: BCD, if the disc is right.
using CdAddress = std::array<uint8_t, 3>;

enum class CdSectorKind : uint8_t {
  // Audio, or a sector that no other kind rebuilds.
  kRaw,
  // No data: the rest of the sector is zero.
  kMode0,
  kMode1,
  // Without a form: nothing after the header can be rebuilt.
  kMode2,
  kMode2Form1,
  kMode2Form2,
  // The specification lets a form 2 sector have zeros for its EDC.
  kMode2Form2NoEdc,
};

// What a sector says that it is, and which of the rules for that it keeps.
struct CdSectorCheck {
  // What the header and the subheader say: kRaw if there is no sync pattern
  // or the mode is unknown. A form is taken from the subheader only if its two
  // copies agree. Never kMode2Form2NoEdc.
  CdSectorKind claimed = CdSectorKind::kRaw;
  bool has_sync = false;
  // Each is true where the kind has no such part.
  bool edc_ok = true;
  // The bytes that must be zero: 8 in mode 1, 2336 in mode 0.
  bool zeros_ok = true;
  // Both parities, over the bytes that the sector has.
  bool ecc_ok = true;
};

// The error detection code of ECMA-130, section 14.3, of `data`.
uint32_t CdEdc(std::span<const uint8_t> data);

CdSectorCheck CheckCdSector(CdSector sector);

// The kind whose payload is the shortest that rebuilds `sector` exactly.
CdSectorKind KindOfCdSector(CdSector sector);

CdAddress CdAddressOf(CdSector sector);

// The part of a sector of `kind` that RebuildCdSector needs.
std::span<const uint8_t> CdPayloadOf(CdSectorKind kind, CdSector sector);
size_t CdPayloadBytes(CdSectorKind kind);

// The reverse of KindOfCdSector, CdAddressOf and CdPayloadOf. kRaw does not use
// `address`. kInvalidArgument if the payload is not CdPayloadBytes(kind) long.
absl::Status RebuildCdSector(CdSectorKind kind, const CdAddress &address,
                             std::span<const uint8_t> payload,
                             std::span<uint8_t, kCdSectorBytes> sector);

}  // namespace refold

#endif  // REFOLD_CD_SECTOR_H_
