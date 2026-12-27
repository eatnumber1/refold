// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// In place of refold/cd_codes.cc in a proof: functions of which it is known
// only that they give the same for the same input.
#include <array>
#include <cstdint>
#include <span>

#include "refold/cd_codes.h"
#include "refold/cd_sector.h"
#include "refold/core/proof/any_function.h"

namespace refold {
namespace {

AnyFunction<kCdSectorBytes, 4, 2> any_edc;
AnyFunction<kCdEccInput, kCdEccBytes, 2> any_ecc;

}  // namespace

uint32_t CdEdc(std::span<const uint8_t> data) {
  std::array<uint8_t, 4> edc = any_edc(data);
  return static_cast<uint32_t>(edc[0]) | static_cast<uint32_t>(edc[1]) << 8 |
         static_cast<uint32_t>(edc[2]) << 16 |
         static_cast<uint32_t>(edc[3]) << 24;
}

std::array<uint8_t, kCdEccBytes> CdEcc(
    std::span<const uint8_t, kCdEccInput> from_header) {
  return any_ecc(from_header);
}

}  // namespace refold
