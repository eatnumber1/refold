// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a packer for RAR 3 or 4 makes the prefix codes of a block, and how it
// writes them. What it chose is stored as the difference from this
// (rar3_chunk_coder.h), so a change makes another version of that.
#ifndef REFOLD_RAR3_CODE_LENGTHS_H_
#define REFOLD_RAR3_CODE_LENGTHS_H_

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"

namespace refold {

// Where symbols are equally rare, versions of the packer differ in which they
// join first.
inline constexpr uint32_t kRar3Orders = 4;

// The lengths of Huffman's code for symbols that come so often, at most
// `longest`: 0 for those that never do. `lengths` has the same size.
void Rar3HuffmanLengths(std::span<const uint32_t> counts, uint32_t order,
                        uint32_t longest, std::span<uint8_t> lengths);

// Of the code that the lengths of a block's four codes are written with, a
// symbol and the number behind it.
struct Rar3LengthRun {
  uint8_t symbol = 0;
  uint8_t more = 0;
};
// How `lengths` are said, after `last` ones if `keep`.
std::vector<Rar3LengthRun> Rar3LengthRuns(const Rar3Lengths &lengths,
                                          const Rar3Lengths &last, bool keep);

using Rar3RunCode = std::array<uint8_t, kRar3CodeLengthSymbols>;
// The spelling of a header (rar3_steps.h) with these. False if the code lacks
// one of the symbols.
[[nodiscard]] bool SpellRar3Lengths(bool keep, const Rar3RunCode &code,
                                    std::span<const Rar3LengthRun> runs,
                                    std::vector<Rar3Bits> &spelling);

}  // namespace refold

#endif  // REFOLD_RAR3_CODE_LENGTHS_H_
