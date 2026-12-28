// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.264 slices in less than CABAC takes, and little
// slower than CABAC is read: a film has to play from it (docs/performance.md).
// Each decision is foreseen from three contexts at most, of what is around it.
//
// It is a side of H264Walk (refold/h264_slice.h), and one class both ways: with
// a FastWriter it takes the elements that the walk gives it, and with a
// FastReader it gives them. What it foresees may be wrong and costs only space;
// but it must be the same both ways, so all of it follows from elements that
// were already coded. Stored data depends on all that the .cc file does.
#ifndef REFOLD_H264_FAST_MODEL_H_
#define REFOLD_H264_FAST_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/fast_step.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

template <class Coder>
class H264FastModel {
 public:
  static bool Knows(const H264Sequence &sequence) {
    return H264History::Knows(sequence);
  }
  // Its kinds in `rare` are below this. Others may be beside them.
  static constexpr uint32_t kKinds = 32;

  // `rare` is over `coder`, and both must outlive this.
  H264FastModel(Coder &coder, FastContexts<Coder> &rare);

  // Before each slice, in the order of the stream. Knows(slice.sequence) must
  // be true. What is foreseen follows from the slices since the first.
  void Begin(const H264ParameterSets::Slice &slice);
  // How many macroblocks it was given. Each takes its time, also one that has
  // hardly a bit.
  uint64_t macroblocks() const { return macroblocks_; }

  // Those of H264Syntax. Anything may be read, also what no stream has.
  bool ok() const { return true; }
  bool Skipped(const H264Place &place, uint32_t near, bool value);
  bool EndOfSlice(const H264Place &place, bool value);
  uint8_t Padding(uint8_t value);
  void Samples(std::span<uint8_t> samples);
  bool Transform8x8(const H264Place &place, uint32_t near, bool value);
  uint8_t Type(const H264Place &place, uint32_t near, uint8_t value);
  bool OnlyFirst(const H264Place &place, bool value);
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
  void Levels(const H264Place &place, H264Block kind, uint32_t near,
              uint32_t rows, H264Levels &levels);

 private:
  using Contexts = FastContexts<Coder>::Contexts;

  // What the next picture and the row below need to know of a macroblock.
  struct Seen {
    // The slice, by its number, or 0.
    uint64_t slice = 0;
    uint8_t type = 0;
    bool has_8x8 = false;
    uint8_t luma = 0;
    uint8_t chroma = 0;
    int32_t quantizer = 0;
    std::array<uint16_t, 3> has_ac = {};
    std::array<std::array<int8_t, 4>, 2> references = {};
  };
  // The sizes of the coefficients of a 4x4 block in scanning order, none above
  // kMostSize, and how many are not 0. An 8x8 block is four of them, each with
  // half the sum of 4 in a row.
  struct Kept {
    std::array<uint8_t, 16> sizes = {};
    uint8_t count = 0;
  };
  // The last blocks of each row or column of a macroblock, of the last one that
  // had any: whoever looks here has to know that there are.
  struct Edge {
    std::array<Kept, 4> luma;
    std::array<std::array<Kept, 4>, 2> chroma;
    Kept luma_dc;
    std::array<Kept, 2> chroma_dc;
    std::array<int8_t, 4> modes = {};
  };
  // Two edges that a block is at, and what is known of it before its levels.
  struct Around;

  // Whether there are any, and which is the last.
  bool HasAny(const Around &around, bool value);
  uint32_t Last(const Around &around, uint32_t value);
  Around AroundOf(const H264Place &place, H264Block kind, uint32_t rows);

  static uint32_t TypeOf(const Seen *seen) {
    return seen == nullptr ? 63 : seen->type;
  }
  // Before the first element of a macroblock.
  void Enter(const H264Place &place);

  Coder &coder_;
  FastContexts<Coder> &rare_;

  uint32_t slice_type_ = 0;
  // Only without it does a block of 8x8 say whether it has coefficients.
  bool has_cabac_ = true;
  int32_t quantizer_ = 0;
  int32_t least_quantizer_ = 0;
  size_t width_ = 0;
  size_t end_ = 0;
  // The number of the last slice, and of the first since the size changed.
  uint64_t slice_ = 0;
  uint64_t first_slice_ = 1;
  // By macroblock, of this picture and of the one before, with what is left of
  // older ones.
  std::vector<Seen> picture_;
  std::vector<Seen> before_;
  size_t entered_ = SIZE_MAX;
  uint64_t macroblocks_ = 0;
  // Of the macroblock that was entered last. nullptr if there is none, or none
  // of this slice.
  const Seen *left_ = nullptr;
  const Seen *above_ = nullptr;
  const Seen *right_ = nullptr;
  const Seen *earlier_ = nullptr;
  Edge left_edge_;
  // By column.
  std::vector<Edge> upper_edges_;
  Edge *upper_edge_ = nullptr;

  // The first coordinate of a vector, for the second.
  int32_t horizontal_ = 0;
  std::array<uint8_t, 4> quarters_ = {};

  std::array<SingleCell, 3> ends_;
  std::vector<SingleCell> motion_bits_;
  std::vector<SingleCell> large_bits_;
  std::array<std::vector<FastCell>, 3> not_zero_;
  std::vector<FastWeights> not_zero_weights_;
  std::array<std::vector<FastCell>, 3> sizes_;
  std::vector<std::array<FastWeights, 3>> size_weights_;
};

template <class Coder>
H264FastModel(Coder &, FastContexts<Coder> &) -> H264FastModel<Coder>;

extern template class H264FastModel<FastReader>;
extern template class H264FastModel<FastWriter>;

}  // namespace refold

#endif  // REFOLD_H264_FAST_MODEL_H_
