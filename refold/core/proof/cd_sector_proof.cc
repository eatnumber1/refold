// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Taking a CD sector apart and building it again (refold/cd_sector.h).
//
// Claim: whatever the 2352 bytes of a sector are, what KindOfCdSector,
// CdAddressOf and CdPayloadOf take from it gives RebuildCdSector the same 2352
// bytes. A sector depends on no other, so this holds for an image of any
// length.
//
// The other way follows. What the first three take from some sector x is built
// into x again, so they take the same from it.
//
// Taken for granted: CdEdc and CdEcc (refold/cd_codes.h) give the same bytes
// for the same input each time. Nothing else: here each is any function, so
// that a mistake in one costs space and never data.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/cd_sector.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

// Each byte is a value of its own: crux then sees that a copy of it is the
// same, which it does not for bytes that CrucibleHavocMemory made.
std::array<uint8_t, kCdSectorBytes> AnySector() {
  std::array<uint8_t, kCdSectorBytes> sector;
  for (uint8_t &byte : sector) byte = AnyByte();
  return sector;
}

// With `kind` known, so are all sizes.
void ProveKind(CdSectorKind kind, CdSector sector) {
  // Any bytes: nothing of the sector may be what was there before.
  std::array<uint8_t, kCdSectorBytes> rebuilt = AnySector();
  bool ok = RebuildCdSector(kind, CdAddressOf(sector),
                            CdPayloadOf(kind, sector), rebuilt)
                .ok();
  Check(ok, "rebuilds");
  uint8_t differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
  for (size_t i = 0; i < kCdSectorBytes; ++i) differs |= sector[i] ^ rebuilt[i];
  Check(differs == 0, "same");
  Reached();
}

void Prove() {
  std::array<uint8_t, kCdSectorBytes> sector = AnySector();
  switch (KindOfCdSector(sector)) {
    case CdSectorKind::kRaw:
      return ProveKind(CdSectorKind::kRaw, sector);
    case CdSectorKind::kMode0:
      return ProveKind(CdSectorKind::kMode0, sector);
    case CdSectorKind::kMode1:
      return ProveKind(CdSectorKind::kMode1, sector);
    case CdSectorKind::kMode2:
      return ProveKind(CdSectorKind::kMode2, sector);
    case CdSectorKind::kMode2Form1:
      return ProveKind(CdSectorKind::kMode2Form1, sector);
    case CdSectorKind::kMode2Form2:
      return ProveKind(CdSectorKind::kMode2Form2, sector);
    case CdSectorKind::kMode2Form2NoEdc:
      return ProveKind(CdSectorKind::kMode2Form2NoEdc, sector);
  }
  Check(false, "kind");
}

}  // namespace

}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
