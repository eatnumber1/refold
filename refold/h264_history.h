// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a model of H.264's elements remembers of the macroblocks before one: of
// this picture and of the one before it in the stream.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_H264_HISTORY_H_
#define REFOLD_H264_HISTORY_H_

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

// The place of each 4x4 block in the order of coding, and the other way.
inline constexpr std::array<uint8_t, 16> kH264Columns = {
    0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
inline constexpr std::array<uint8_t, 16> kH264Rows = {0, 0, 1, 1, 0, 0, 1, 1,
                                                      2, 2, 3, 3, 2, 2, 3, 3};
inline constexpr std::array<uint8_t, 16> kH264Blocks = {
    0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};

// What later macroblocks, and the next picture, need to know of one. The
// coefficients are without their signs, and none is more than 255.
struct H264Seen {
  // The slice, by its number, or 0.
  uint64_t slice = 0;
  // Only once the walk is done with it.
  H264Macroblock macroblock;
  int32_t quantizer = 0;
  std::array<uint8_t, 4> quarter_types = {};
  std::array<int8_t, 16> modes = {};
  std::array<uint8_t, 16> luma_dc = {};
  std::array<uint8_t, 256> luma = {};
  std::array<std::array<uint8_t, 8>, 2> chroma_dc = {};
  std::array<std::array<uint8_t, 128>, 2> chroma = {};
  // Which of luma and chroma are negative.
  std::bitset<256> luma_signs;
  std::array<std::bitset<8>, 2> chroma_dc_signs;
  std::array<std::bitset<128>, 2> chroma_signs;
};

class H264History {
 public:
  // Blocks like the one that is coded, with as many coefficients or none, and
  // how many coefficients of each are not 0, or -1 if it is not there.
  struct Neighbour {
    std::span<const uint8_t> levels;
    int32_t count = -1;
  };
  struct Neighbours {
    Neighbour left;
    Neighbour above;
    // In the picture before.
    Neighbour before;
    // Of the second chroma plane: in the first.
    Neighbour other;
  };

  // The most macroblocks that a picture may have: those of level 5.2. Beyond
  // it a few bytes would take much memory.
  static constexpr size_t kMostMacroblocks = 36'864;
  static bool Knows(const H264Sequence &sequence);

  // Before each slice, in the order of the stream. Knows(slice.sequence) must
  // be true.
  void Begin(const H264ParameterSets::Slice &slice);
  // Before the first element of each macroblock.
  void Enter(const H264Place &place, int32_t quantizer);

  // In macroblocks.
  uint32_t width() const { return width_; }
  size_t size() const { return end_; }

  // These are of the macroblock that was entered last. All but now() are
  // nullptr if there is none, or none of this slice.
  H264Seen &now() { return *now_; }
  const H264Seen *left() const { return left_; }
  const H264Seen *above() const { return above_; }
  // In the same place of the picture before.
  const H264Seen *earlier() const { return earlier_; }
  // The one that is so many to the right and below.
  const H264Seen *At(int32_t columns, int32_t rows) const;

  // Its type, or 63 of none.
  static int32_t TypeOf(const H264Seen *seen);
  // 1 to 9 for the modes of a 4x4 block, and others for what has none.
  int32_t ModeOf(const H264Seen *seen, uint32_t column, uint32_t row) const;

  // Of a block of `size` coefficients, before it is known. `rows` is that of
  // H264Syntax::Coefficients().
  Neighbours NeighboursOf(const H264Place &place, H264Block kind, uint32_t rows,
                          size_t size);
  // Remembers a block, once it is known.
  void Keep(const H264Place &place, H264Block kind,
            std::span<const int32_t> values);

 private:
  static Neighbour LumaOf(const H264Seen *seen, uint32_t column, uint32_t row,
                          bool is_8x8);

  uint64_t slice_ = 0;
  uint32_t width_ = 0;
  size_t end_ = 0;
  // By macroblock, of this picture and of the one before, with what is left of
  // older ones. This one's slices have numbers from `begin_`, and that one's
  // from `before_begin_`.
  std::vector<H264Seen> picture_;
  std::vector<H264Seen> before_;
  uint64_t before_begin_ = 1;
  uint64_t begin_ = 1;
  // The number of the one that was entered, and those around it.
  size_t at_ = 0;
  H264Seen *now_ = nullptr;
  const H264Seen *left_ = nullptr;
  const H264Seen *above_ = nullptr;
  const H264Seen *earlier_ = nullptr;
};

}  // namespace refold

#endif  // REFOLD_H264_HISTORY_H_
