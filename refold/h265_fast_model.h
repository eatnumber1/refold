// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.265 slices like H265Model (refold/h265_model.h), in
// about a tenth of the time, and saves about two thirds as much. So a film can
// be read as fast as it plays, also one of a high bitrate.
//
// Most of such a film are coefficients. Whether one is 0, and how large it is,
// hang on one context each, which says how large those around it are and those
// in the same place of the blocks to the left and above. Signs and the lower
// bits of large ones are stored as they are.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_H265_FAST_MODEL_H_
#define REFOLD_H265_FAST_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/fast_step.h"
#include "refold/h265_around.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"

namespace refold {

// A side of H265Walk: one that writes takes elements, and one that reads gives
// them.
template <bool kReads>
class H265FastModel {
 public:
  // Its kinds of rare elements are below this. Whoever has their contexts may
  // have others beside them.
  static constexpr uint32_t kKinds = 34;
  using Coder = FastCoder<kReads>;

  // Both must outlive this.
  H265FastModel(Coder &coder, FastContexts<Coder> &contexts)
      : coder_(coder), contexts_(contexts) {}

  // Before each slice, in the order of the stream. What is foreseen follows
  // from the slices since the first. False if the slice depends on another that
  // was not the last one, or if no walk over it can be done.
  bool Begin(const H265ParameterSets::Slice &slice);
  // The one of the slice, for the walk.
  H265Picture &picture() { return pictures_.last(); }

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
  void BeginBlock(const H265Place &place, H265Block &block);
  H265Spot Last(const H265Block &block, H265Spot value);
  bool HasSquare(const H265Block &block, const H265SquarePlace &at, bool value);
  void Coefficients(const H265Block &block, const H265SquarePlace &at,
                    H265Square &square);
  void EndBlock(const H265Block &block);

 private:
  // What a block of coefficients leaves for those to the right and below.
  struct Kept {
    // Of each sixteenth of it, the mean size of a coefficient, times 16.
    std::array<uint16_t, 16> means = {};
    // Of all sizes.
    uint32_t sum = 0;
    // The logarithm of how wide it is, and the last column and row with any.
    uint8_t size = 0;
    uint8_t column = 0;
    uint8_t row = 0;
  };

  const H265Picture &picture() const { return pictures_.last(); }

  // Those of FastContexts. Every context has the type of the slice too.
  using Contexts = typename FastContexts<Coder>::Contexts;
  Contexts WithType(Contexts contexts) const {
    for (uint32_t &context : contexts) context += slice_type_ * 0x9E37'79B1U;
    return contexts;
  }
  bool Bit(bool value, uint32_t kind, uint32_t set, const Contexts &contexts) {
    return contexts_.Bit(value, kind, set, WithType(contexts));
  }
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 const Contexts &contexts) {
    return contexts_.Unary(value, most, kind, set, WithType(contexts));
  }
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                const Contexts &contexts) {
    return contexts_.Tree(value, bits, kind, set, WithType(contexts));
  }
  // A bit that is rarer still, or that little can be foreseen of.
  bool Rare(bool value, uint32_t context) {
    return coder_.Bit(value, rare_[context * 0x9E37'79B1U >> 20]);
  }

  // The block to the left of a place, or above it. One without any if there is
  // none.
  const Kept &KeptAt(const H265Block &block, bool is_left) const;
  void SetBeside();
  // How large a coefficient is that is not 0. `cells` are those of its context.
  uint32_t Size(std::array<SingleCell, 16> &cells, uint32_t value);

  Coder &coder_;
  FastContexts<Coder> &contexts_;
  std::vector<SingleCell> rare_ = std::vector<SingleCell>(4096);

  uint32_t slice_type_ = 0;
  int32_t slice_quantizer_ = 0;
  uint32_t temporal_ = 0;
  // ChromaArrayType
  uint32_t chroma_ = 1;
  // The last change of the quantizer.
  int32_t last_change_ = 0;
  H265Pictures pictures_;

  // How far the sizes around a coefficient, and those of the blocks beside,
  // tell apart: rough steps.
  static constexpr size_t kNears = 16;
  static constexpr size_t kBesides = 8;
  static constexpr size_t kDiagonals = 5;
  // Whether a coefficient is not 0: by CABAC's own context for that, by the
  // sizes around it and by those beside.
  std::vector<SingleCell> not_zero_ = std::vector<SingleCell>(
      size_t{H265SignificantContextsOf::kCount} * kNears * kBesides);
  // Its size: by whether it is of chroma, by its diagonal, by the sizes beside
  // and by those around it.
  std::vector<std::array<SingleCell, 16>> sizes_ =
      std::vector<std::array<SingleCell, 16>>(2 * kDiagonals * kBesides *
                                              kNears);

  // By plane, the last block in each row of cells, and in each column.
  std::array<std::vector<Kept>, 3> lefts_;
  std::array<std::vector<Kept>, 3> aboves_;

  // The block that is coded: its size and whether it is of chroma; that with
  // how it is predicted and scanned and whether it skips its transform; its
  // quantizer in rough steps; and its mode or shape.
  uint32_t kind_ = 0;
  uint32_t type_ = 0;
  uint32_t quantizer_ = 0;
  uint32_t mode_ = 0;
  const Kept *left_ = nullptr;
  const Kept *above_ = nullptr;
  // How large the coefficients of both are, in rough steps: on the whole, and
  // in each sixteenth.
  uint32_t density_ = 0;
  std::array<uint8_t, 16> beside_ = {};
  Kept kept_;
  // The sizes of its coefficients so far, with room for those that are looked
  // at beyond its edges, which are 0.
  static constexpr size_t kWide = 40;
  static constexpr size_t kBeyond = 3;
  std::array<uint8_t, kWide * (32 + kBeyond)> levels_ = {};
};
extern template class H265FastModel<false>;
extern template class H265FastModel<true>;

}  // namespace refold

#endif  // REFOLD_H265_FAST_MODEL_H_
