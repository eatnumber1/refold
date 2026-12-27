// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_codes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/algorithm/container.h"

namespace refold {
namespace {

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

}  // namespace

uint32_t CdEdc(std::span<const uint8_t> data) {
  static constexpr std::array<uint32_t, 256> kTable = EdcTable();
  uint32_t edc = 0;
  for (uint8_t byte : data) edc = edc >> 8 ^ kTable[(edc ^ byte) & 0xFF];
  return edc;
}

std::array<uint8_t, kCdEccBytes> CdEcc(
    std::span<const uint8_t, kCdEccInput> from_header) {
  // P's bytes come after the input: together they are what Q covers.
  constexpr size_t kPBytes = 172;
  std::array<uint8_t, kCdEccInput + kPBytes> covered;
  std::array<uint8_t, kPBytes> p = kP.Of(from_header);
  absl::c_copy(from_header, covered.begin());
  absl::c_copy(p, std::span(covered).subspan<kCdEccInput>().begin());
  std::array<uint8_t, kCdEccBytes> ecc;
  absl::c_copy(p, ecc.begin());
  absl::c_copy(kQ.Of(covered), std::span(ecc).subspan<kPBytes>().begin());
  return ecc;
}

}  // namespace refold
