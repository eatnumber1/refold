// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.265 slices in less than CABAC takes, by foreseeing
// each from more of what came before: from the elements around it in this
// picture and in one before.
// It is a side of H265Walk (refold/h265_slice.h), and one class both ways: with
// a MixingCoder that writes it takes elements, and with one that reads it gives
// them. What it foresees must be the same both ways, so all of it follows from
// elements that were already coded.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_H265_MODEL_H_
#define REFOLD_H265_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <span>
#include <vector>

#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/mixing_coder.h"

namespace refold {

class H265Model {
 public:
  // Its kinds of bits are below this. The coder may have others beside them.
  static constexpr uint32_t kKinds = 104;

  // `coder` must outlive this.
  explicit H265Model(MixingCoder &coder) : coder_(coder) {}

  // Before each slice, in the order of the stream. What is foreseen follows
  // from the slices since the first. False if the slice depends on another that
  // was not the last one, or if no walk over it can be done.
  bool Begin(const H265ParameterSets::Slice &slice);
  // The one of the slice, for the walk.
  H265Picture &picture() { return picture_; }

  // Those of H265Syntax. Anything may be read, also what no stream has.
  bool ok() const { return true; }
  void Start(H265Start) {}
  void KeepForBelow() {}
  void KeepForNext() {}
  void EndOfPart() {}
  void Restart() {}
  bool EndOfSlice(const H265Place &place, bool value);
  uint8_t Padding(uint8_t value);
  bool MergesOffsets(const H265Place &place, bool is_above, bool value);
  uint32_t OffsetType(const H265Place &place, uint32_t plane, uint32_t value);
  uint32_t Offset(const H265Place &place, uint32_t plane, uint32_t type,
                  uint32_t number, uint32_t before, uint32_t most,
                  uint32_t value);
  bool OffsetSign(const H265Place &place, bool value);
  uint32_t OffsetBand(const H265Place &place, uint32_t plane, uint32_t value);
  uint32_t OffsetEdge(const H265Place &place, uint32_t plane, uint32_t value);
  bool Split(const H265Place &place, uint32_t near, bool value);
  bool Lossless(const H265Place &place, bool value);
  bool Skipped(const H265Place &place, uint32_t near, bool value);
  bool Intra(const H265Place &place, bool value);
  H265Shape Shape(const H265Place &place, bool is_smallest, bool may_be_unequal,
                  H265Shape value);
  bool HasSamples(const H265Place &place, bool value);
  void Samples(std::span<uint8_t> samples);
  using Modes = std::array<uint32_t, 3>;
  bool IsForeseen(const H265Place &place, uint32_t number, bool value);
  uint32_t ForeseenMode(const H265Place &place, const Modes &foreseen,
                        uint32_t value);
  uint32_t OtherMode(const H265Place &place, uint32_t number,
                     const Modes &foreseen, uint32_t value);
  uint32_t ChromaMode(const H265Place &place, uint32_t luma, uint32_t value);
  bool Merges(const H265Place &place, const H265Part &part, bool value);
  uint32_t Candidate(const H265Place &place, const H265Part &part,
                     uint32_t most, uint32_t value);
  uint32_t Lists(const H265Place &place, const H265Part &part, bool may_be_both,
                 uint32_t value);
  uint32_t Reference(const H265Place &place, const H265Part &part,
                     uint32_t most, uint32_t value);
  std::array<int32_t, 2> Motion(const H265Place &place, const H265Part &part,
                                std::array<int32_t, 2> value);
  bool Predictor(const H265Place &place, const H265Part &part, bool value);
  bool HasResidual(const H265Place &place, bool value);
  bool SplitTransform(const H265Place &place, const H265Transform &transform,
                      bool value);
  bool HasChroma(const H265Place &place, const H265Transform &transform,
                 uint32_t plane, uint32_t half, std::array<uint32_t, 2> others,
                 bool value);
  bool HasLuma(const H265Place &place, const H265Transform &transform,
               uint32_t chroma, bool value);
  int32_t QuantizerChange(const H265Place &place, int32_t value);
  bool ChangesChromaQuantizer(const H265Place &place, bool value);
  uint32_t ChromaQuantizer(const H265Place &place, uint32_t most,
                           uint32_t value);
  void Coefficients(const H265Place &place, H265Block &block,
                    std::span<int32_t> values);

 private:
  using Contexts = std::initializer_list<uint32_t>;

  // The cells around a block: to the left of its first sample, above it, above
  // and to the right of it, and in the same place of a picture before. nullptr
  // for one that is not there.
  struct Around {
    const H265Cell *left = nullptr;
    const H265Cell *above = nullptr;
    const H265Cell *right = nullptr;
    const H265Cell *before = nullptr;
  };

  // A block of coefficients that later ones are foreseen from.
  struct Kept {
    // Where they begin in `levels_`.
    size_t at = 0;
    // The logarithm of how wide it is, and the last column and row with any.
    uint32_t size = 0;
    uint32_t column = 0;
    uint32_t row = 0;
    // Of their sizes, and how many are not 0.
    int32_t sum = 0;
    int32_t count = 0;
  };
  // One of those around, or none.
  struct Neighbour {
    std::span<const int8_t> levels;
    uint32_t size = 0;
    uint32_t column = 0;
    uint32_t row = 0;
    int32_t sum = 0;
    // -1 if there is no such block.
    int32_t count = -1;

    // The size of the level at a place of a block that is as large as `other`,
    // or -1.
    int32_t LevelAt(uint32_t x, uint32_t y, uint32_t other) const;
    // Of it and those around it.
    int32_t SumAround(uint32_t x, uint32_t y, uint32_t other) const;
    // -1, 0 or 1; or 3 if this block has another size.
    int32_t SignAt(uint32_t x, uint32_t y, uint32_t other) const;
    // The last column or row in the measure of one that is as large as `other`,
    // in rough steps.
    uint32_t LastIn(bool is_row, uint32_t other) const;
  };

  // What the coefficients of one block are foreseen from.
  struct Work;

  // The rows of some contexts, by their first cells (MixingCoder::Row).
  struct Rows {
    std::array<uint32_t, MixingCoder::kMostContexts> at = {};
    size_t count = 0;
  };
  Rows RowsOf(uint32_t kind, Contexts contexts);
  // With the cell `cell` of each row.
  bool BitIn(const Rows &rows, uint32_t cell, bool value, uint32_t kind,
             uint32_t set);
  bool Bit(bool value, uint32_t kind, uint32_t set, Contexts contexts);
  // A number of at most `most`, in unary.
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 Contexts contexts);
  // One of `bits` bits, the highest first.
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                Contexts contexts);

  const H265Cell *Before(uint32_t x, uint32_t y) const;
  Around AroundOf(uint32_t x, uint32_t y, uint32_t width) const;
  uint32_t OffsetsNear(const H265Place &place, uint32_t plane) const;
  uint32_t MotionSize(const H265Part &part, const Around &around,
                      uint32_t coordinate, const H265Place &place,
                      uint32_t value);

  Neighbour NeighbourOf(uint32_t plane, uint32_t x, uint32_t y) const;
  void SkipsTransform(const H265Place &place, H265Block &block, Work &work);
  H265Spot Last(const H265Block &block, Work &work, H265Spot value);
  bool HasSquare(const H265Block &block, const Work &work, uint32_t number,
                 bool value);
  bool IsNotZero(const Work &work, uint32_t square, uint32_t spot, bool must,
                 bool value);
  uint32_t Level(Work &work, uint32_t value);
  void Signs(const H265Block &block, Work &work, std::span<int32_t> values);
  // What the residual at the edges of the blocks around says of this one's, and
  // what this one's says of later ones.
  void ForeseeEdges(const H265Block &block, Work &work) const;
  void KeepEdges(const H265Block &block, std::span<const int32_t> values);
  void Keep(const H265Block &block, std::span<const int32_t> values);

  MixingCoder &coder_;
  // Which of the types the slice has: every context has it.
  uint32_t slice_type_ = 0;
  int32_t slice_quantizer_ = 0;
  uint32_t temporal_ = 0;
  // ChromaArrayType
  uint32_t chroma_ = 1;
  // The last change of the quantizer, and whether the last four blocks that
  // could skip their transforms did.
  int32_t last_change_ = 0;
  uint32_t last_skips_ = 0;

  H265Picture picture_;
  // The last ones, and the one of them that is closest in the order of showing.
  std::deque<H265Picture> before_;
  const H265Picture *closest_ = nullptr;

  // The coefficients of the picture, each at most 127, and its blocks. For each
  // cell the number of its block, of luma and both chroma planes, if the cell
  // says that it has any.
  std::vector<int8_t> levels_;
  std::vector<Kept> kept_;
  std::vector<std::array<uint32_t, 3>> kept_of_cells_;
  // For luma and both chroma planes: the residual that the last coded block in
  // each row of samples has at its right edge, and that in each column at its
  // lower edge. Which scale it has does not matter.
  std::array<std::vector<int32_t>, 3> right_edges_;
  std::array<std::vector<int32_t>, 3> lower_edges_;
};

}  // namespace refold

#endif  // REFOLD_H265_MODEL_H_
