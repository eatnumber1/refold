// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.264 slices in less than CABAC takes, by foreseeing
// each from more of what came before: from the elements around it in this
// picture and in the one before.
//
// It is a side of WalkH264Slice (refold/h264_slice.h), and one class both ways:
// with a MixingCoder that writes it takes the elements that the walk gives it,
// and with one that reads it gives them. What it foresees may be wrong and
// costs only space; but it must be the same both ways, so all of it follows
// from elements that were already coded.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_H264_MODEL_H_
#define REFOLD_H264_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder.h"

namespace refold {

class H264Model {
 public:
  // The most macroblocks that a picture may have: those of level 5.2. Beyond
  // it a few bytes would take much memory.
  static constexpr size_t kMostMacroblocks = 36'864;
  static bool Knows(const H264Sequence &sequence);
  // Its kinds of bits are below this. The coder may have others beside them.
  static constexpr uint32_t kKinds = 96;

  // `coder` must outlive this.
  explicit H264Model(MixingCoder &coder) : coder_(coder) {}

  // Before each slice, in the order of the stream. Knows(slice.sequence) must
  // be true. What is foreseen follows from the slices since the first.
  void Begin(const H264ParameterSets::Slice &slice);

  // Those of H264Syntax. Anything may be read, also what no stream has.
  bool ok() const { return true; }
  bool Skipped(const H264Place &place, uint32_t near, bool value);
  bool EndOfSlice(const H264Place &place, bool value);
  uint8_t Padding(uint8_t value);
  void Samples(std::span<uint8_t> samples);
  bool Transform8x8(const H264Place &place, uint32_t near, bool value);
  uint8_t Type(const H264Place &place, uint32_t near, uint8_t value);
  uint8_t QuarterType(const H264Place &place, uint8_t value);
  uint32_t Reference(const H264Place &place, uint32_t near, uint32_t value);
  int32_t Motion(const H264Place &place, uint32_t coordinate, uint32_t near,
                 int32_t value);
  int8_t IntraMode(const H264Place &place, int8_t value);
  uint8_t ChromaMode(const H264Place &place, uint32_t near, uint8_t value);
  bool HasLuma(const H264Place &place, uint32_t near, bool value);
  uint8_t HasChroma(const H264Place &place, uint32_t near, uint32_t near_all,
                    uint8_t value);
  int32_t QuantizerChange(const H264Place &place, bool after_change,
                          int32_t value);
  bool Coefficients(const H264Place &place, H264Block kind, uint32_t near,
                    uint32_t rows, std::span<int32_t> values);

 private:
  using Contexts = std::initializer_list<uint32_t>;

  // What later macroblocks, and the next picture, need to know of one. The
  // coefficients are without their signs, and none is more than 255.
  struct Seen {
    // The slice, by its number, or 0.
    uint64_t slice = 0;
    H264Macroblock macroblock;
    int32_t quantizer = 0;
    std::array<uint8_t, 4> quarter_types = {};
    std::array<int8_t, 16> modes = {};
    std::array<uint8_t, 16> luma_dc = {};
    std::array<uint8_t, 256> luma = {};
    std::array<std::array<uint8_t, 8>, 2> chroma_dc = {};
    std::array<std::array<uint8_t, 128>, 2> chroma = {};
  };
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

  void Enter(const H264Place &place);
  const Seen *At(const H264Place &place, int32_t columns, int32_t rows) const;
  static int32_t TypeOf(const Seen *seen);
  int32_t ModeOf(const Seen *seen, uint32_t column, uint32_t row) const;
  static Neighbour LumaOf(const Seen *seen, uint32_t column, uint32_t row,
                          bool is_8x8);
  Neighbours NeighboursOf(const H264Place &place, H264Block kind, uint32_t rows,
                          size_t size) const;

  bool Bit(bool value, uint32_t kind, uint32_t set, Contexts contexts);

  // The rows of some contexts, by their first cells (MixingCoder::Row). `which`
  // is below 256 and tells rows of the same contexts apart.
  struct Rows {
    std::array<uint32_t, MixingCoder::kMostContexts> at = {};
    size_t count = 0;
  };
  Rows RowsOf(uint32_t kind, uint32_t which, Contexts contexts);
  uint32_t RowOf(uint32_t kind, uint32_t place, uint32_t context);
  bool BitIn(const Rows &rows, uint32_t cell, bool value, uint32_t kind,
             uint32_t set);
  // A number of at most `most`, in unary.
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 Contexts contexts);
  // One of `bits` bits, the highest first.
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                Contexts contexts);

  MixingCoder &coder_;
  // Which of the types the slice has: every context has it.
  uint32_t slice_type_ = 0;
  uint64_t slice_ = 0;
  uint32_t width_ = 0;
  size_t end_ = 0;
  int32_t slice_quantizer_ = 0;
  int32_t quantizer_ = 0;
  int32_t least_quantizer_ = 0;
  // The first coordinate of a vector, for the second.
  int32_t horizontal_ = 0;
  // By macroblock, of this picture and of the one before, with what is left of
  // older ones. This one's slices have numbers from `begin_`, and that one's
  // from `before_begin_`.
  std::vector<Seen> picture_;
  std::vector<Seen> before_;
  uint64_t before_begin_ = 1;
  uint64_t begin_ = 1;
  Seen *now_ = nullptr;
  const Seen *left_ = nullptr;
  const Seen *above_ = nullptr;
  const Seen *earlier_ = nullptr;
};

}  // namespace refold

#endif  // REFOLD_H264_MODEL_H_
