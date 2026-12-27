// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The filters that RAR 3 and 4 put over data before they pack it, undone. An
// archive has each as a program for a virtual machine, but RAR makes only
// these, so they are known by the program's checksum.
#ifndef REFOLD_RAR3_FILTERS_H_
#define REFOLD_RAR3_FILTERS_H_

#include <cstdint>
#include <span>
#include <vector>

namespace refold {

// The distances of x86's calls, and of its jumps too if `jumps`. `offset` is
// that of the data in its file.
void UndoRarE8(std::span<uint8_t> data, bool jumps, uint32_t offset);
// Those of Itanium's branches.
void UndoRarItanium(std::span<uint8_t> data, uint32_t offset);
// The next ones return as many bytes as they are given. They stand apart by
// channel there, and side by side here.
std::vector<uint8_t> UndoRarDelta(std::span<const uint8_t> data,
                                  uint32_t channels);
// Of an image whose lines have `stride` bytes, and its first red at `red`.
std::vector<uint8_t> UndoRarRgb(std::span<const uint8_t> data, uint32_t stride,
                                uint32_t red);
std::vector<uint8_t> UndoRarAudio(std::span<const uint8_t> data,
                                  uint32_t channels);

}  // namespace refold

#endif  // REFOLD_RAR3_FILTERS_H_
