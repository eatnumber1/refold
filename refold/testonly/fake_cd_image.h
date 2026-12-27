// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Raw images of CDs that nobody made. Unlike those of fake_disc.h they need no
// sheet, and their addresses are what a disc has.
#ifndef REFOLD_TESTONLY_FAKE_CD_IMAGE_H_
#define REFOLD_TESTONLY_FAKE_CD_IMAGE_H_

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>

#include "refold/cd_sector.h"

namespace refold {

// Sectors of one kind that follow each other, the first at `frame`. Their
// payload is random bytes below `values`: fewer pack better. Those of kRaw have
// no address. The bytes are the same each time.
std::string MakeCdSectors(CdSectorKind kind, size_t count, uint64_t frame,
                          std::mt19937 &random, uint32_t values = 256);

// Sectors of mode 1 from the address 00:02:00 on that hold `data`, which is as
// long as whole sectors are.
std::string MakeMode1Image(std::string_view data);

// An image of about 1.6 MB: a track of mode 1 with one sector that is damaged,
// one of mode 2 where the two forms alternate as in a film, and one of sound.
// Half of the data comes twice, further apart than the hunks of a CHD are long.
std::string MakeCdImage();

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_CD_IMAGE_H_
