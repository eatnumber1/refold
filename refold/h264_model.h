// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.264 slices in less than CABAC takes, by foreseeing
// each from more of what came before: from the elements around it in this
// picture and in the one before, and the signs of coefficients from the
// pictures themselves (refold/h264_signs.h).
//
// It is a side of H264Walk (refold/h264_slice.h), and one class both ways:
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

#include "refold/h264_decoder.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_signs.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder.h"

namespace refold {

class H264Model {
 public:
  static bool Knows(const H264Sequence &sequence) {
    return H264History::Knows(sequence);
  }
  // Its kinds of bits are below this. The coder may have others beside them.
  static constexpr uint32_t kKinds = 96;

  // `coder` must outlive this.
  explicit H264Model(MixingCoder &coder) : coder_(coder) {}

  // Before each slice, in the order of the stream. Knows(slice.sequence) must
  // be true. What is foreseen follows from the slices since the first.
  void Begin(const H264ParameterSets::Slice &slice);
  // How many macroblocks were walked, and how many the pictures have that were
  // begun, together: how long all of it took follows from them and from how
  // many bits there were. A picture is made whole even if its slices have few
  // of its macroblocks, and slices may have the same ones again.
  uint64_t macroblocks() const { return macroblocks_; }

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
  // The signs of a block, from the first coefficient to the last: the others
  // are known then. A coder that reads has only sizes in `values`. `kinds` says
  // what kind of block it is, in what kind of macroblock.
  void Signs(const H264Place &place, H264Block kind, int32_t kinds,
             std::span<int32_t> values);
  // A number of at most `most`, in unary.
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 Contexts contexts);
  // One of `bits` bits, the highest first.
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                Contexts contexts);

  MixingCoder &coder_;
  // Which of the types the slice has: every context has it.
  uint32_t slice_type_ = 0;
  int32_t slice_quantizer_ = 0;
  int32_t quantizer_ = 0;
  int32_t least_quantizer_ = 0;
  // The first coordinate of a vector, for the second.
  int32_t horizontal_ = 0;
  H264History history_;
  uint64_t macroblocks_ = 0;
  // Whether the decoder knows this slice. If not, nothing is foreseen of its
  // signs.
  bool sees_ = false;
  H264Decoder decoder_;
  H264Signs signs_{decoder_};
};

}  // namespace refold

#endif  // REFOLD_H264_MODEL_H_
