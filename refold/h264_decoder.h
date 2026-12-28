// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes the pictures of an H.264 stream of its elements (ITU-T H.264, 8).
//
// It is a side of H264Walk (refold/h264_slice.h) that is given the
// elements. A model that sees the pictures foresees more than one that knows
// only the elements, and whoever reads needs the same pictures as the writer.
// So all is done in integers, and whatever a stream has, also one that is cut
// or damaged, has one result.
#ifndef REFOLD_H264_DECODER_H_
#define REFOLD_H264_DECODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "refold/h264_deblocking.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_prediction.h"
#include "refold/h264_references.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/h264_transform.h"

namespace refold {

class H264Decoder {
 public:
  // Of all pictures together: those that are kept, the one that is made and one
  // that stands for those that are missing. Twice what a stream of level 5.2
  // keeps (table A-1). More would take too much memory.
  static constexpr size_t kMostMacroblocks = 368'640;
  // Those that are not known are fields, may choose between fields and frames
  // for each pair of macroblocks, or have 4:4:4 or blocks that are not
  // transformed. Frames are known also where others may be fields. A field is
  // then missing, as any other picture that was not seen.
  static bool Knows(const H264ParameterSets::Slice &slice);

  // Whether the slice is the first one of another picture than those before
  // (7.4.1.2.4).
  bool BeginsPicture(const H264ParameterSets::Slice &slice) const;
  // Before each slice, in the order of the stream. Knows(slice) must be true.
  // Ends the picture before if this is another one.
  //
  // Each picture takes time for all of its macroblocks, also if its slices are
  // a few bytes and have only one. Who takes streams from anywhere has to limit
  // how many macroblocks it begins for the bytes that it was given.
  void Begin(const H264ParameterSets::Slice &slice);
  // Ends the picture, if there is one. Nothing more may come of it.
  void End();
  // The picture that was begun last, or nullptr. It is as others are predicted
  // from it only after End(). It is there until another picture begins.
  const H264Frame *frame() const { return frame_; }

  // For a model, before the coefficients of a block are given: from then until
  // the next call, frame() has the samples that the block is predicted as, and
  // all that come before it. Of kLumaDc that is the whole of luma, and of
  // kChromaDc all of both planes. Blocks have to be asked for in their order,
  // and any may be left out.
  //
  // The pictures are the same whether it is called or not, if each slice comes
  // to its end. One that stops within a macroblock leaves there what was asked
  // for. So whoever keeps such a picture has to ask alike when writing and
  // reading.
  void Foresee(const H264Place &place, H264Block kind);
  // The same before anything is known of the coefficients: the motion of the
  // macroblock is all there, and so is its luma if that is predicted as a
  // whole.
  void ForeseeWhole() { Prepare(); }
  // Before it is known whether a macroblock is skipped: frame() has the motion
  // that it has if it is. Not in a slice of I.
  void ForeseeSkipped(const H264Place &place);
  // What is foreseen of a vector, before its first coordinate is known.
  H264Vector ForeseeMotion(const H264Place &place);
  // And of the mode of a block.
  int8_t ForeseeMode(const H264Place &place) const;

  // The pictures that this slice may use, by list. None is nullptr. There are
  // none once the picture has ended.
  const std::vector<H264Reference> &references(size_t list) const {
    return lists_[list];
  }
  // All that are kept. They are there until the picture ends.
  std::vector<const H264Frame *> Kept() const { return references_.frames(); }
  // Of luma, without what more bits add to it.
  int32_t quantizer() const { return quantizer_; }

  // What a motion makes of the samples at (left, top) of a plane, which may be
  // outside of it: at most 16x16. `to` has rows of 16 samples. At least one
  // reference of the motion has to be there, and both be of this slice.
  using Samples16 = std::array<uint16_t, 256>;
  struct Parts {
    // Of each list alone, or twice the same if the motion has only one.
    std::array<Samples16, 2> lists;
    Samples16 both;
  };
  void Predict(const H264Motion &motion, size_t plane, int32_t left,
               int32_t top, uint32_t width, uint32_t height,
               Parts &parts) const;

  // Those of H264Syntax.
  bool Skipped(const H264Place &place, uint32_t near, bool value);
  bool EndOfSlice(const H264Place &place, bool value);
  uint8_t Padding(uint8_t value) { return value; }
  void Samples(std::span<const uint8_t> samples);
  bool Transform8x8(const H264Place &, uint32_t, bool value) { return value; }
  uint8_t Type(const H264Place &place, uint32_t near, uint8_t value);
  bool OnlyFirst(const H264Place &, bool value) { return value; }
  uint8_t QuarterType(const H264Place &place, uint8_t value);
  uint32_t Reference(const H264Place &, uint32_t, uint32_t value) {
    return value;
  }
  int32_t Motion(const H264Place &place, uint32_t coordinate, uint32_t near,
                 int32_t value);
  int8_t IntraMode(const H264Place &place, int8_t value);
  uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t value) {
    return value;
  }
  bool HasLuma(const H264Place &, uint32_t, bool value) { return value; }
  uint8_t HasChroma(const H264Place &, uint32_t, uint32_t, uint8_t value) {
    return value;
  }
  int32_t QuantizerChange(const H264Place &place, bool after_change,
                          int32_t value);
  bool Coefficients(const H264Place &place, H264Block kind, uint32_t near,
                    uint32_t rows, std::span<const int32_t> values);

 private:
  // The elements of a macroblock that are needed once all of it is there.
  struct Contents {
    std::array<uint8_t, 4> quarter_types = {};
    std::array<int32_t, 16> luma_dc = {};
    std::array<int32_t, 256> luma = {};
    // Which blocks of it were given, by their numbers.
    uint32_t has_luma = 0;
    std::array<std::array<int32_t, 8>, 2> chroma_dc = {};
    std::array<std::array<int32_t, 128>, 2> chroma = {};
    std::vector<uint8_t> samples;
  };
  // What another block says of the motion of one.
  struct Neighbour {
    bool is_there = false;
    // -1 if it does not use the list.
    int32_t reference = -1;
    H264Vector vector;
  };
  // The size of a part, for which one neighbour may count alone (8.4.1.3).
  struct Part {
    uint32_t column = 0;
    uint32_t row = 0;
    uint32_t columns = 4;
    uint32_t rows = 4;
  };

  void Enter(const H264Place &place);
  // Whether a macroblock that is this far away is there, in the same slice.
  const H264Edges *At(int32_t columns, int32_t rows) const;
  // Whether its samples may be used by an intra macroblock.
  bool IsUsable(int32_t columns, int32_t rows) const;

  H264Motion &MotionAt(uint32_t column, uint32_t row);
  // Of the block at (column, row) of this macroblock or beside it, as long as
  // it comes before the block at (from_column, from_row).
  Neighbour MotionOf(size_t list, int32_t column, int32_t row,
                     uint32_t from) const;
  std::array<Neighbour, 3> NeighboursOf(size_t list, const Part &part) const;
  H264Vector Foresee(size_t list, int32_t reference, const Part &part) const;
  void SetMotion(size_t list, const Part &part, int32_t reference,
                 H264Vector vector);
  // The motion that is not coded, and which pictures the rest is from.
  void BeginMotion();
  void MakeSkipped();
  // Of the blocks of a quarter of B that follows from other macroblocks.
  void MakeDirect(uint32_t quarter);
  void ForeseeDirect();
  H264Motion SpatialDirect(const H264Motion *beside) const;
  H264Motion TemporalDirect(const H264Motion *beside) const;

  void MakeInter();
  void MakeInterArea(uint32_t column, uint32_t row, uint32_t size);
  void SampleInter(const H264Motion &motion, size_t plane, size_t x, size_t y,
                   uint32_t width, uint32_t height);
  // What follows from the elements before the coefficients: the motion and what
  // is predicted as a whole.
  void Prepare();
  H264Area LumaArea(uint32_t block);
  // Up to this block, with the coefficients of those before. 16 is the end.
  void PredictLuma(uint32_t block);
  void AddLuma(uint32_t block);
  void PredictChroma();
  // Forgets the pictures that nothing needs any more.
  void DropPictures();
  // Adds the coefficients of the blocks before `end` that have none yet.
  void AddChroma(size_t plane, size_t end);
  void MakeSamples();
  H264Around AroundBlock(uint32_t column, uint32_t row, uint32_t size) const;
  H264Around AroundMacroblock() const;
  H264Area AreaOf(size_t plane, size_t x, size_t y, uint32_t width,
                  uint32_t height);
  uint32_t bits(size_t plane) const {
    return plane == 0 ? slice_.sequence.luma_bits : slice_.sequence.chroma_bits;
  }

  uint32_t chroma_height() const {
    return slice_.sequence.chroma == 1 ? 8 : 16;
  }
  uint32_t luma_step() const { return now_->has_8x8 ? 4 : 1; }

  H264References references_;
  bool is_open_ = false;
  // The first slice of the picture, and this one.
  H264ParameterSets::Slice first_;
  H264ParameterSets::Slice slice_;
  // frame_, and those that references_ keeps.
  std::vector<std::unique_ptr<H264Frame>> pictures_;
  H264Frame *frame_ = nullptr;
  // Stands for pictures that are not there.
  std::unique_ptr<const H264Frame> blank_;
  uint64_t frames_ = 0;
  uint32_t slices_ = 0;
  H264Scales scales_;
  std::array<std::vector<H264Reference>, 2> lists_;
  // By the pictures of both lists: how much the second one counts, of 64.
  std::vector<std::vector<int32_t>> implicit_;

  // By macroblock, and by 4x4 block of the whole picture: -1 if it is not
  // intra.
  std::vector<H264Edges> edges_;
  std::vector<int8_t> modes_;

  const H264Macroblock *now_ = nullptr;
  size_t macroblock_ = 0;
  // Its place, in macroblocks.
  size_t column_ = 0;
  size_t row_ = 0;
  Contents contents_;
  int32_t quantizer_ = 0;
  bool is_prepared_ = false;
  // The blocks of luma before this are predicted, and all but the last of them
  // have their coefficients.
  static constexpr uint32_t kAllOfLuma = 17;
  uint32_t luma_end_ = 0;
  std::array<int32_t, 16> luma_dc_ = {};
  bool has_chroma_ = false;
  // How many blocks of each plane have their coefficients.
  std::array<size_t, 2> chroma_end_ = {};
  bool has_motion_ = false;
  bool has_direct_ = false;
  H264Motion direct_;
  H264Vector foreseen_;
  H264Vector vector_;
};

}  // namespace refold

#endif  // REFOLD_H264_DECODER_H_
