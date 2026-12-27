// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The filters that RAR 3 and 4 put over data before they pack it, done and
// undone. An archive has each as a program for a virtual machine, but RAR makes
// only these, so they are known by the program's checksum.
#ifndef REFOLD_RAR3_FILTERS_H_
#define REFOLD_RAR3_FILTERS_H_

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {

enum class Rar3FilterKind : uint8_t {
  // The distances of x86's calls.
  kE8,
  // And of its jumps.
  kE8E9,
  // Those of Itanium's branches.
  kItanium,
  // The bytes of each of registers[0] channels stand together, as differences.
  kDelta,
  // The same of an image whose lines have registers[0] bytes, at least 3, and
  // whose first red is at registers[1].
  kRgb,
  // And of sound with registers[0] channels.
  kAudio,
};

// One use of a filter.
struct Rar3FilterUse {
  Rar3FilterKind kind = Rar3FilterKind::kE8;
  // In all that is unpacked.
  uint64_t begin = 0;
  uint64_t length = 0;
  std::array<uint32_t, 7> registers = {};
};

// Undoes `filter` in the bytes that it is for, which begin at `offset` in their
// file.
void UndoRarFilter(const Rar3FilterUse &filter, uint32_t offset,
                   std::vector<uint8_t> &data);
// What RAR packs for `data`. Undone, it gives `data` again, but not where a
// call is at 2^31 or behind it in the file, nor for no channels, which make
// zeros of anything. It need not be the only one that does: a packer can write
// others. So whoever needs what was packed has to compare.
void ApplyRarFilter(const Rar3FilterUse &filter, uint32_t offset,
                    std::vector<uint8_t> &data);

}  // namespace refold

#endif  // REFOLD_RAR3_FILTERS_H_
