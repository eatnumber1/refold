// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two codes of a CD's data sector (ECMA-130, section 14 and annex A). Each
// is a function of the bytes it is given and nothing else, which is all that
// the proof of cd_sector.h needs to know of them.
#ifndef REFOLD_CD_CODES_H_
#define REFOLD_CD_CODES_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

// The error detection code of ECMA-130, section 14.3, of `data`.
uint32_t CdEdc(std::span<const uint8_t> data);

// What the error correction code covers: the sector from its header on, up to
// the code itself.
inline constexpr size_t kCdEccInput = 2064;
inline constexpr size_t kCdEccBytes = 276;

// The P parity of the input and then the Q parity, which covers P too.
std::array<uint8_t, kCdEccBytes> CdEcc(
    std::span<const uint8_t, kCdEccInput> from_header);

}  // namespace refold

#endif  // REFOLD_CD_CODES_H_
