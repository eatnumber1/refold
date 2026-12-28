// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Calls in machine code say how far away what they call is. The place itself is
// the same in every call of one function, so it packs better. These steps put
// one for the other, and back, whether the bytes are machine code or not
// (refold/core/proof/branch_step_proof.cc).
//
// Stored data depends on this.
#ifndef REFOLD_BRANCH_STEP_H_
#define REFOLD_BRANCH_STEP_H_

#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

// `kPlace` puts the place for the distance, and `kDistance` the other way.
enum class BranchForm : uint8_t { kPlace, kDistance };

// The bytes at `at` of the data, of which there are 5: a call or jump of x86,
// if they begin with one that goes less than 16 MiB. Returns after how many
// bytes the next may begin. That hangs on the first byte alone, which no other
// step changes, so that the way back finds the same ones.
constexpr size_t StepX86Branch(BranchForm form, uint32_t at,
                               std::span<uint8_t, 5> code) {
  if ((code[0] & 0xFE) != 0xE8) return 1;
  if (code[4] != 0 && code[4] != 0xFF) return 5;
  uint32_t number =
      uint32_t{code[1]} | uint32_t{code[2]} << 8 | uint32_t{code[3]} << 16;
  // Its highest byte stays, so that the way back sees the same.
  number = form == BranchForm::kPlace ? number + at : number - at;
  code[1] = static_cast<uint8_t>(number);
  code[2] = static_cast<uint8_t>(number >> 8);
  code[3] = static_cast<uint8_t>(number >> 16);
  return 5;
}

// The same of the 4 bytes at `at`, which should be a multiple of 4: a call of
// PowerPC.
constexpr size_t StepPowerPcBranch(BranchForm form, uint32_t at,
                                   std::span<uint8_t, 4> code) {
  uint32_t word = uint32_t{code[0]} << 24 | uint32_t{code[1]} << 16 |
                  uint32_t{code[2]} << 8 | uint32_t{code[3]};
  if ((word & 0xFC00'0003) != 0x4800'0001) return 4;
  // Of whole words, so that nothing carries into them from the lowest bits.
  at &= 0x03FF'FFFC;
  uint32_t number = form == BranchForm::kPlace ? word + at : word - at;
  word = 0x4800'0001 | (number & 0x03FF'FFFC);
  code[0] = static_cast<uint8_t>(word >> 24);
  code[1] = static_cast<uint8_t>(word >> 16);
  code[2] = static_cast<uint8_t>(word >> 8);
  code[3] = static_cast<uint8_t>(word);
  return 4;
}

}  // namespace refold

#endif  // REFOLD_BRANCH_STEP_H_
