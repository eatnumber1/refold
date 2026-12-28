// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the elements of H.264 slices for the deep archive, where only the size
// counts. It foresees each from the elements around it, as H264Model does, and
// from the pictures, which it makes along the way (refold/h264_foresight.h).
//
// It is a side of H264Walk (refold/h264_slice.h), and one class both ways:
// with a DeepCoder that writes it takes the elements that the walk gives it,
// and with one that reads it gives them.
//
// `Float` is ExactFloat or SoftFloat (refold/exact_float.h), which write and
// read the same bytes. Whoever uses ExactFloat has to ask HasExactFloats()
// first, on the same thread.
//
// Stored data depends on all that the .cc file does.
#ifndef REFOLD_H264_DEEP_MODEL_H_
#define REFOLD_H264_DEEP_MODEL_H_

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>

#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/h264_decoder.h"
#include "refold/h264_foresight.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

template <class Float>
class H264DeepModel {
 public:
  // Its kinds of bits are below this. The coder may have others beside them.
  static constexpr uint32_t kKinds = 64;

  static bool Knows(const H264ParameterSets::Slice &slice) {
    return H264Decoder::Knows(slice) && H264History::Knows(slice.sequence);
  }

  // `coder` must outlive this.
  explicit H264DeepModel(DeepCoder<Float> &coder)
      : coder_(coder), foresight_(decoder_, history_) {}
  H264DeepModel(const H264DeepModel &) = delete;
  H264DeepModel &operator=(const H264DeepModel &) = delete;

  // Before each slice, in the order of the stream. Knows(slice) must be true.
  // What is foreseen follows from the slices since the first. A picture takes
  // time for all of its macroblocks, as with H264Decoder::Begin().
  void Begin(const H264ParameterSets::Slice &slice);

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
  bool Coefficients(const H264Place &place, H264Block kind, uint32_t near,
                    uint32_t rows, std::span<int32_t> values);

 private:
  using Contexts = std::initializer_list<uint32_t>;
  using Foresight = H264Foresight<Float>;
  using Opinions = std::span<const Float>;

  bool Bit(bool value, uint32_t kind, uint32_t set, Contexts contexts,
           Opinions opinions = {});
  // One of a macroblock's head, with an opinion of the network's.
  bool HeadBit(const H264Place &place, typename Foresight::Head head, size_t at,
               bool value, uint32_t kind, uint32_t set, Contexts contexts);
  // Bit `at` of a number, with `at` added to each context.
  bool BitOf(uint32_t at, bool value, uint32_t kind, uint32_t set,
             Contexts contexts, Opinions opinions = {});
  // A number of at most `most`, in unary.
  uint32_t Unary(uint32_t value, uint32_t most, uint32_t kind, uint32_t set,
                 Contexts contexts);
  // One of `bits` bits, the highest first. `code` codes each: it takes the
  // number of the bit in the tree, and the bit.
  template <class Code>
  static uint32_t Tree(uint32_t value, uint32_t bits, Code code);
  uint32_t Tree(uint32_t value, uint32_t bits, uint32_t kind, uint32_t set,
                Contexts contexts);
  // Of `count` bits that nothing is known of.
  uint32_t Rest(uint32_t value, uint32_t count, uint32_t kind);

  // What the contexts of a block's bits have in common.
  struct Block {
    H264History::Neighbours near;
    int32_t kinds = 0;
    int32_t quantizer = 0;
    int32_t count_near = 0;
    int32_t motion = 0;
    int32_t blocks = 0;
    int32_t expected = 0;
  };
  bool HasAny(const H264Place &place, H264Block kind, const Block &block,
              bool value);

  DeepCoder<Float> &coder_;
  H264Decoder decoder_;
  H264History history_;
  Foresight foresight_;
  // Which of the types the slice has: every context has it.
  uint32_t slice_type_ = 0;
  // Only without it does a block of 8x8 say whether it has coefficients.
  bool has_cabac_ = true;
  int32_t slice_quantizer_ = 0;
  // The first coordinate of a vector, for the second.
  int32_t horizontal_ = 0;
  typename Foresight::Skip skip_;
};

extern template class H264DeepModel<ExactFloat>;
extern template class H264DeepModel<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_H264_DEEP_MODEL_H_
