// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the pictures say of the elements of H.264 before they are known, for the
// deep archive's model (refold/h264_deep_model.h).
//
// The encoder codes what its prediction misses. The samples beside a block show
// how much a prediction misses there, and other predictions of the same block,
// by the motion of its neighbours or from other pictures, show in which
// direction. All of that is known to the reader too, once it has made the
// pictures so far. What each of it is worth is learned along the way.
//
// It gives contexts, which are numbers that say something as they are, and
// opinions, which are logits. All may be wrong and cost only space, but must be
// the same for writer and reader. So whatever is asked while writing has to be
// asked while reading, in the same order.
//
// `Float` is ExactFloat or SoftFloat (refold/exact_float.h). Whoever uses
// ExactFloat has to ask HasExactFloats() first, on the same thread. Stored data
// depends on all that is in here.
#ifndef REFOLD_H264_FORESIGHT_H_
#define REFOLD_H264_FORESIGHT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "refold/exact_float.h"
#include "refold/h264_decoder.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/least_squares.h"
#include "refold/small_network.h"

namespace refold {

template <class Float>
class H264Foresight {
 public:
  // Both must outlive this. The decoder is given each element once it is
  // known, and the history too, by whoever has this.
  H264Foresight(H264Decoder &decoder, H264History &history);

  // After those of the decoder and the history.
  void Begin(const H264ParameterSets::Slice &slice);

  // Before Skipped() and Type().
  struct Skip {
    uint32_t coarse = 0;
    uint32_t coarser = 0;
  };
  // Not in a slice of I: that has nothing to skip.
  Skip OfSkip(const H264Place &place);
  // Of a slice of I, instead.
  void Enter();

  // What a macroblock's elements before the coefficients are. `place` is below
  // 100 and tells apart what is asked.
  enum class Head : uint8_t { kSkipped, kLuma, k8x8, kAny, kTypeOfB, kType };
  Float OfHead(const H264Place &place, Head head, size_t at);
  // After the bit that the last OfHead() was for.
  void LearnHead(bool bit) { head_network_.Learn(bit); }

  // Of the difference of a vector from what the standard foresees. Has to be
  // asked for the first coordinate and then for the second, whose `horizontal`
  // is what the first one was.
  struct Motion {
    std::array<uint32_t, 3> sizes = {};
    std::array<uint32_t, 2> found = {};
    // With signs.
    std::array<int32_t, 4> near = {};
  };
  Motion OfMotion(const H264Place &place, uint32_t coordinate,
                  int32_t horizontal);
  // Two opinions each, or none. Whether the difference, which has at least
  // `bits` bits, has more.
  using Opinions = std::span<const Float>;
  Opinions OfMotionSize(uint32_t bits);
  // Whether the next bit after `upper` is 1. There are `rest` bits below it.
  Opinions OfMotionBit(uint32_t upper, uint32_t rest);
  Opinions OfMotionSign(uint32_t magnitude);

  std::array<uint32_t, 2> OfMode(const H264Place &place);
  std::array<uint32_t, 3> OfLuma(const H264Place &place, uint32_t near);
  std::array<uint32_t, 3> OfQuantizer(const H264Place &place, uint32_t after);
  void LearnQuantizer(int32_t change);

  // Before a block's coefficients. False if nothing is known of this kind, and
  // then the rest may not be asked.
  bool BeginBlock(const H264Place &place, H264Block kind);
  // How much is expected of the whole block.
  int32_t OfBlock() const { return expected_block_; }

  // What is known of a block so far, whose coefficients come from the last to
  // the first.
  struct Known {
    // By row and column, at most 15 each. Two more, which are 0.
    std::array<std::array<int32_t, 10>, 10> levels = {};
    int32_t count = 0;
    int32_t sum = 0;
    // How many are above 1.
    int32_t large = 0;
    int32_t last = 0;
  };
  struct Level {
    int32_t coarse = 0;
    int32_t fine = 0;
  };
  // Of the coefficient at `at` of those that are coded, before anything of it.
  // `next` and `beyond` are the sums of the known ones beside it.
  Level OfLevel(size_t at, const Known &known, int32_t next, int32_t beyond);
  // An opinion on whether its size is more than `level`, of 0 to 6.
  Float OfLevelBit(size_t level) {
    return level_networks_[kind_].Foresee(level_inputs_, spot_, level);
  }
  void LearnLevelBit(bool bit) { level_networks_[kind_].Learn(bit); }
  // Which sign is expected: 0 for none, and more the surer it is.
  int32_t OfSign();
  Float OfSignBit(int32_t magnitude);
  void LearnSignBit(bool bit) { sign_networks_[kind_].Learn(bit); }
  // The coefficient, once it is known.
  void Learn(int32_t value);

 private:
  static constexpr size_t kViews = 9;
  static constexpr size_t kSignInputs = 27;
  static constexpr size_t kSizeInputs = 17;
  static constexpr size_t kNetworkInputs = 64;
  using Values = std::array<Float, 64>;
  using Row = std::array<Float, 8>;
  using Signs = LeastSquares<Float, kSignInputs>;
  using Sizes = LeastSquares<Float, kSizeInputs>;
  using Change = LeastSquares<Float, 6>;
  using Network = SmallNetwork<Float>;
  // Coefficients of a block like this one, as they are in scanning order, or
  // nothing.
  struct Like {
    bool is_there = false;
    std::array<int16_t, 64> values = {};
  };
  // A vector that was tried: its difference from the foreseen one, and how
  // likely it is by two measures.
  struct Tried {
    int32_t x = 0;
    int32_t y = 0;
    std::array<Float, 2> weights;
  };
  // Of one coordinate, for all that have it.
  struct Fit {
    int32_t value = 0;
    std::array<Float, 2> weights;
  };

  const H264Frame &frame() const { return *decoder_.frame(); }
  const H264Motion &MotionAt(const H264Frame &frame, size_t column,
                             size_t row) const {
    return frame.motion[row * frame.blocks_in_row + column];
  }
  int32_t bits(size_t plane) const {
    return static_cast<int32_t>(plane == 0 ? slice_.sequence.luma_bits
                                           : slice_.sequence.chroma_bits);
  }
  void SetPlace(const H264Place &place);
  // How far quantized values of 1 are apart, in samples.
  Float Step(size_t plane) const;
  int32_t Sample(size_t plane, size_t x, size_t y) const {
    const H264Plane &from = frame().planes[plane];
    return from.samples[y * from.width + x];
  }
  // The size of the texture in a square of a plane, in half steps of a power
  // of two.
  template <class At>
  static int32_t Texture(uint32_t size, At at);

  // What the motion of the block at (column, row) of this macroblock misses in
  // the row that is `away` above it, and in the column to its left. In units of
  // samples. Those that are not known are 0.
  void MissAround(size_t column, size_t row, uint32_t size, int32_t away,
                  bool only_outside, Row &above, Row &left) const;
  void MissOfQuarters();
  static Float SizeOf(const Row &row);

  template <class Cost>
  void SearchFrom(H264Vector foreseen, Cost &cost);
  void Search(const H264Place &place);
  int32_t Scaled(const H264Frame &from, size_t column, size_t row, size_t list,
                 uint32_t coordinate, int64_t distance) const;
  bool IsKnown(int64_t column, int64_t row) const;
  template <class Still, class One>
  Opinions Odds(Still still, One one);

  Like LikeOf(const H264Seen *seen, H264Block kind, size_t plane,
              size_t block) const;
  void FindLikes(const H264Place &place, H264Block kind);
  void ViewLuma(const H264Place &place);
  void ViewChroma(const H264Place &place, H264Block kind);
  // Sets one view to the transform of `samples` over the step.
  void SetView(size_t view, const Values &samples);
  void SetEdges(const Row &above, const Row &left);
  size_t PlaceOf(size_t at) const;
  std::array<Float, kSignInputs> SignInputs(size_t at) const;
  std::array<Float, kSizeInputs> SizeInputs(size_t at, int32_t next,
                                            int32_t beyond) const;

  H264Decoder &decoder_;
  H264History &history_;
  H264ParameterSets::Slice slice_;

  // The macroblock's place, in macroblocks.
  size_t column_ = 0;
  size_t row_ = 0;
  const H264Macroblock *now_ = nullptr;
  // By quarter of it, how much its motion misses above and to the left.
  std::array<Row, 4> misses_above_ = {};
  std::array<Row, 4> misses_left_ = {};
  std::array<Float, 10> head_inputs_ = {};
  Network head_network_;
  std::array<Float, 6> change_inputs_ = {};
  Change change_;

  H264Vector foreseen_;
  bool has_found_ = false;
  H264Vector found_;
  int64_t cost_ = 0;
  int64_t first_cost_ = 0;
  std::vector<Tried> tried_;
  std::vector<Fit> fits_;
  std::array<Float, 2> odds_ = {};

  // The block. `side_` is how many coefficients it has in a row, and `first_`
  // where the first of those that are coded stands.
  bool has_block_ = false;
  H264Block block_kind_ = H264Block::kLumaDc;
  size_t plane_ = 0;
  size_t side_ = 0;
  size_t first_ = 0;
  // Which sets of weights it has: by its kind, and by the kind of macroblock.
  size_t kind_ = 0;
  size_t macroblock_kind_ = 0;
  // What each prediction or edge says of the coefficients, in rows, over the
  // step between two values.
  std::array<Values, kViews> views_ = {};
  // The misses beside it, transformed along the edge: in the first row or
  // column, and in the second one. And how much of the first the known
  // coefficients explain.
  Row edge_above_ = {};
  Row edge_left_ = {};
  Row next_above_ = {};
  Row next_left_ = {};
  Row told_above_ = {};
  Row told_left_ = {};
  Float edges_;
  std::array<Like, 3> likes_ = {};
  int32_t expected_block_ = 0;
  // Of the coefficient that is asked for.
  size_t at_ = 0;
  size_t spot_ = 0;
  Float expected_;
  std::array<Float, kSizeInputs> size_inputs_ = {};
  std::array<Float, kNetworkInputs> level_inputs_ = {};
  // What luma was predicted as in this macroblock, where a block had
  // coefficients.
  std::array<uint16_t, 256> luma_ = {};
  uint32_t has_luma_ = 0;

  std::vector<Signs> signs_;
  std::vector<Signs> late_signs_;
  std::vector<Sizes> sizes_;
  std::vector<Network> level_networks_;
  std::vector<Network> sign_networks_;
};

extern template class H264Foresight<ExactFloat>;
extern template class H264Foresight<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_H264_FORESIGHT_H_
