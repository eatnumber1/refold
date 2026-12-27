// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the models of H.264's elements make their contexts of. Stored data
// depends on all of it.
#ifndef REFOLD_H264_MEASURES_H_
#define REFOLD_H264_MEASURES_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold::h264_measures {

struct Spot {
  uint8_t column = 0;
  uint8_t row = 0;
};

// Where each coefficient of a square block stands, in scanning order (the
// zig-zag scan, 8.5.6 and 8.5.7).
template <size_t kSide>
constexpr std::array<Spot, kSide * kSide> MakeScan() {
  std::array<Spot, kSide * kSide> scan;
  Spot spot;
  bool goes_up = true;
  for (Spot &place : scan) {
    place = spot;
    uint8_t &ahead = goes_up ? spot.column : spot.row;
    uint8_t &back = goes_up ? spot.row : spot.column;
    if (ahead == kSide - 1) {
      ++back;
      goes_up = !goes_up;
    } else if (back == 0) {
      ++ahead;
      goes_up = !goes_up;
    } else {
      ++ahead;
      --back;
    }
  }
  return scan;
}
inline constexpr std::array<Spot, 16> kScan4x4 = MakeScan<4>();
inline constexpr std::array<Spot, 64> kScan8x8 = MakeScan<8>();

// One number for some.
template <class... Values>
uint32_t All(Values... values) {
  uint32_t hash = 0;
  ((hash = (hash ^ (static_cast<uint32_t>(values) + 64)) * 0x2545'F491U +
           (hash >> 17)),
   ...);
  return hash;
}

inline uint32_t Magnitude(int32_t value) {
  return value < 0 ? 0U - static_cast<uint32_t>(value)
                   : static_cast<uint32_t>(value);
}

// Its size in rough steps: 0, 1, 2, up to 4, up to 7, up to 15 and so on.
inline int32_t Rough(int32_t value) {
  uint32_t size = Magnitude(value);
  if (size < 3) return static_cast<int32_t>(size);
  return size < 5 ? 3 : std::bit_width(size) + 1;
}

inline int32_t RoughWithSign(int32_t value) {
  return value < 0 ? -Rough(value) : Rough(value);
}

// The level at `at`, at most 15, or -1.
inline int32_t LevelAt(std::span<const uint8_t> levels, size_t at) {
  return at < levels.size() ? std::min<int32_t>(levels[at], 15) : -1;
}

// Of those around `at`, in scanning order.
inline int32_t SumAround(std::span<const uint8_t> levels, size_t at) {
  int32_t sum = 0;
  for (size_t i = at < 2 ? 0 : at - 2; i < std::min(levels.size(), at + 3);
       ++i) {
    sum += levels[i];
  }
  return sum;
}

inline int32_t LastOf(std::span<const uint8_t> levels) {
  for (size_t i = levels.size(); i > 0; --i) {
    if (levels[i - 1] != 0) return static_cast<int32_t>(i - 1);
  }
  return -1;
}

}  // namespace refold::h264_measures

#endif  // REFOLD_H264_MEASURES_H_
