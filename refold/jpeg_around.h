// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the models of JPEG pictures (refold/jpeg_model.h) foresee each number of
// a block from: the blocks to the left and above, the numbers of the block that
// came before, and the other components. A model looks around each block, and
// then takes its numbers one after the other.
//
// `Float` is as in refold/exact_float.h. Stored data depends on every number in
// here, and on the order in which they are added.
#ifndef REFOLD_JPEG_AROUND_H_
#define REFOLD_JPEG_AROUND_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "refold/eight_floats.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"

namespace refold {

// Two components of colour are told apart, and what is beyond them is taken for
// the second.
inline constexpr size_t kKinds = 3;

// The numbers of a block are those of eight rows, and so are what is kept of
// each.
inline constexpr size_t kSide = 8;

template <class Float>
using BlockFloats = std::array<EightFloats<Float>, kSide>;

// How much of the size of each frequency a row of eight samples has at its
// edge, half a sample beyond the last one. It is times the square root of 2.
// At the other edge every second one is the other way round.
template <class Float>
constexpr EightFloats<Float> kAtEdge = {
    {Float(0.707106781F), Float(1.0F), Float(1.0F), Float(1.0F), Float(1.0F),
     Float(1.0F), Float(1.0F), Float(1.0F)}};
template <class Float>
constexpr EightFloats<Float> kPerEdge = {
    {Float(1.41421356F), Float(1.0F), Float(1.0F), Float(1.0F), Float(1.0F),
     Float(1.0F), Float(1.0F), Float(1.0F)}};
// The same as the line through the last two samples has it.
template <class Float>
constexpr EightFloats<Float> kLineAtEdge = {
    {Float(0.707106781F), Float(1.05544311F), Float(1.19447758F),
     Float(1.34474958F), Float(1.41421356F), Float(1.32374799F),
     Float(1.03596491F), Float(0.5704206F)}};
template <class Float>
constexpr EightFloats<Float> OtherEdge(EightFloats<Float> edge) {
  for (size_t i = 1; i < kSide; i += 2) {
    edge[i] = Float::FromBits(edge[i].bits() ^ 0x8000'0000U);
  }
  return edge;
}

template <class Float>
Float SizeOf(Float value) {
  return value < Float() ? Float() - value : value;
}
template <class Float>
Float Whole(int32_t value) {
  return FromWhole<Float>(value);
}

// Which way the lines in a block go, as far as its two lowest frequencies say.
inline constexpr size_t kSlopes = 5;

// The ways in which a number is foreseen, of which the last says 0. A vector of
// them has two more that are unused.
inline constexpr size_t kWays = 6;

template <class Float>
class JpegSurroundings {
 public:
  using Eight = EightFloats<Float>;

  // What is known of a block after it: how wrong each number was foreseen, in
  // steps of its quantizer, and each way on average, without those.
  struct Known {
    BlockFloats<Float> errors = {};
    Eight ways = Eight::All(Float(8.0F));
  };
  struct Plane {
    uint32_t across = 0;
    std::array<Float, kJpegBlock> quantizers;
    std::array<Float, kJpegBlock> inverses;
    // The last row of blocks of the row of MCUs before, and what is known of
    // it and, below it, of those of this one.
    std::vector<JpegBlock> above;
    std::vector<Known> known;
  };

  // The blocks around one, and what follows from them and from the numbers of
  // the block that are known.
  struct Around {
    // The number of the component, up to kKinds.
    uint32_t kind = 0;
    const Plane *plane = nullptr;
    bool has_left = false;
    bool has_above = false;
    const JpegBlock *left = nullptr;
    const JpegBlock *above = nullptr;
    const JpegBlock *corner = nullptr;
    const JpegBlock *next_above = nullptr;
    const Known *left_known = nullptr;
    const Known *above_known = nullptr;
    const Known *next_above_known = nullptr;
    // The blocks of the first component and of the one before, where this one
    // is.
    std::array<int32_t, kJpegBlock> first = {};
    const JpegBlock *before = nullptr;
    // Without the quantizers.
    BlockFloats<Float> left_values;
    BlockFloats<Float> above_values;
    BlockFloats<Float> values;
    // What each row of the block has to have at its left edge, and each column
    // at the top, less what the numbers so far make there; and the same for the
    // lines through the last two samples.
    Eight left_edge;
    Eight above_edge;
    Eight left_line;
    Eight above_line;
    // How many numbers are not 0 in the two blocks, from each place on.
    std::array<uint8_t, kJpegBlock + 1> left_over;
    // For Slope(): the product of the lowest two frequencies, and the squares.
    Float product;
    Float across;
    Float down;
    size_t slope = 0;
    // How wrong each way was of late, times `ways_weight`.
    Eight ways;
    Float ways_weight = Float(0.5F);
    // The numbers so far.
    uint32_t nonzeros = 0;
    uint32_t zeros = 0;
    uint32_t sum = 0;
    Float late;
  };

  // What is foreseen of a number, in steps of its quantizer. The steps below
  // fill it, in their order.
  struct Foreseen {
    using Inputs = std::array<Eight, 2>;
    // What a sum of sixteen numbers foresees it from.
    Inputs inputs;
    Eight ways;
    // The ways together, by how well they did in this block and around it.
    Float blend;
    // The way that did best, and how wrong it was.
    size_t best = 0;
    Float best_error;
    // What says how far off it will be.
    Inputs sizes;
  };

  explicit JpegSurroundings(const JpegLayout &layout) : layout_(layout) {
    for (size_t i = 0; i < layout_.components.size(); ++i) {
      const JpegComponent &component = layout_.components[i];
      Plane &plane = planes_.emplace_back();
      plane.across = layout_.BlocksAcross(i);
      plane.above.resize(plane.across);
      plane.known.resize(size_t{plane.across} * (component.down + 1));
      for (size_t k = 0; k < kJpegBlock; ++k) {
        plane.quantizers[k] =
            Whole<Float>(std::max<int32_t>(component.quantizers[k], 1));
        plane.inverses[k] = Float(1.0F) / plane.quantizers[k];
      }
    }
  }

  // Calls `code` with each block of the next row, and what is around it. What
  // it returns is known of the block from then on.
  template <class Code>
  void ForEachBlock(JpegMcuRow &row, Code code) {
    for (size_t i = 0; i < planes_.size(); ++i) {
      Plane &plane = planes_[i];
      uint32_t down = layout_.components[i].down;
      for (uint32_t y = 0; y < down; ++y) {
        for (uint32_t x = 0; x < plane.across; ++x) {
          Around around = LookAround(row, i, x, y);
          size_t place = size_t{y} * plane.across + x;
          plane.known[place + plane.across] =
              code(row.blocks[i][place], around);
        }
      }
    }
    for (size_t i = 0; i < planes_.size(); ++i) {
      Plane &plane = planes_[i];
      std::ranges::copy(std::span(row.blocks[i]).last(plane.across),
                        plane.above.begin());
      std::ranges::copy(std::span(plane.known).last(plane.across),
                        plane.known.begin());
    }
    is_first_ = false;
  }

  static Float At(const BlockFloats<Float> &block, size_t k) {
    return block[k / kSide][k % kSide];
  }
  // The first number is larger than the others, and learned as an eighth.
  static Float PartOf(size_t k) { return Float(k == 0 ? 0.125F : 1.0F); }
  static Float WholeOf(size_t k) { return Float(k == 0 ? 8.0F : 1.0F); }

  // Sets the inputs, and the ways that are known without them.
  static void ForeseeInputs(const Around &around, size_t k,
                            Foreseen &foreseen) {
    size_t u = k % kSide;
    size_t v = k / kSide;
    Float inverse = around.plane->inverses[k];
    Float by_left;
    Float by_left_line;
    if (around.has_left) {
      by_left = around.left_edge[v] * inverse * kPerEdge<Float>[u];
      by_left_line = around.left_line[v] * inverse;
    }
    Float by_above;
    Float by_above_line;
    if (around.has_above) {
      by_above = around.above_edge[u] * inverse * kPerEdge<Float>[v];
      by_above_line = around.above_line[u] * inverse;
    }
    auto value = [&](size_t at) { return At(around.values, at) * inverse; };
    Float first = Whole<Float>(around.first[k]);
    Float before = Whole<Float>((*around.before)[k]);
    Float last_across = u > 0 ? value(k - 1) : Float();
    Float last_down = v > 0 ? value(k - kSide) : Float();
    Float diagonal = u > 0 && v > 0 ? value(k - kSide - 1) : Float();
    typename Foreseen::Inputs &inputs = foreseen.inputs;
    inputs[0] = {{Whole<Float>((*around.left)[k]),
                  Whole<Float>((*around.above)[k]),
                  Whole<Float>((*around.corner)[k]), by_left, by_above,
                  by_left_line, by_above_line, first}};
    inputs[1] = {{before, last_across, last_down,
                  u > 1 ? value(k - 2) : Float(),
                  v > 1 ? value(k - 2 * kSide) : Float(), diagonal,
                  u + 1 < kSide && v > 0 ? value(k - kSide + 1) : Float(),
                  v + 1 < kSide && u > 0 ? value(k + kSide - 1) : Float()}};
    for (Eight &eight : inputs) {
      eight = Clamped(eight * PartOf(k), Float(-400.0F), Float(400.0F));
    }
    Float by_edges = (by_left + by_above) * Float(0.5F);
    foreseen.ways = {{by_left, by_above, by_edges}};
  }

  // Sets what the ways say together, with the two that the inputs gave.
  static void ForeseeBlend(const Around &around, size_t k, Float by_all,
                           Float by_slope, Foreseen &foreseen) {
    // Those that were nearer in this block count more.
    foreseen.ways[3] = by_all;
    foreseen.ways[4] = by_slope;
    Float inverse = around.plane->inverses[k];
    Float per_weight = inverse / (around.ways_weight + Float(0.1F));
    Eight errors = (around.ways + Float(0.3F)) * per_weight + Float(0.15F);
    Eight weights = Eight::All(Float(1.0F)) / (errors * errors);
    for (size_t i = kWays; i < kEight; ++i) weights[i] = Float();
    foreseen.blend = Clamped((weights * foreseen.ways).Sum() / weights.Sum(),
                             Float(-4096.0F), Float(4096.0F));
    for (size_t i = 1; i < kWays; ++i) {
      if (around.ways[i] < around.ways[foreseen.best]) foreseen.best = i;
    }
    foreseen.best_error = around.ways[foreseen.best] * per_weight;
  }

  // Sets the sizes. `mean` is what the inputs said, and `size_around` how large
  // the numbers next to this one are in the blocks to the left and above.
  static void ForeseeSizes(const Around &around, size_t k, Float mean,
                           Float size_around, Foreseen &foreseen) {
    size_t u = k % kSide;
    size_t v = k / kSide;
    Float inverse = around.plane->inverses[k];
    auto value = [&](size_t at) { return At(around.values, at) * inverse; };
    typename Foreseen::Inputs &sizes = foreseen.sizes;
    sizes[0] = {{Whole<Float>(std::abs((*around.left)[k]) +
                              std::abs((*around.above)[k])),
                 size_around * inverse,
                 u == 0 || k == 1 ? Float() : SizeOf(value(k - 1)),
                 v == 0 || k == kSide ? Float() : SizeOf(value(k - kSide)),
                 u == 0 || v == 0 || k == kSide + 1
                     ? Float()
                     : SizeOf(value(k - kSide - 1)),
                 around.late * inverse, SizeOf(Whole<Float>(around.first[k])),
                 SizeOf(Whole<Float>((*around.before)[k]))}};
    sizes[1] = {
        {At(around.left_known->errors, k), At(around.above_known->errors, k),
         At(around.next_above_known->errors, k),
         SizeOf(foreseen.ways[3] - foreseen.ways[4]), foreseen.best_error,
         SizeOf(foreseen.ways[0] - foreseen.ways[1]),
         SizeOf(foreseen.blend - mean), WholeOf(k)}};
    for (Eight &eight : sizes) {
      eight = Clamped(eight * PartOf(k), Float(), Float(400.0F));
    }
  }

  // Takes the number after it was coded.
  static void Take(const Foreseen &foreseen, size_t k, int32_t value,
                   Around &around) {
    size_t u = k % kSide;
    size_t v = k / kSide;
    Float quantizer = around.plane->quantizers[k];
    Float number = Whole<Float>(value);
    Eight distances = Eight::All(number) - foreseen.ways;
    for (size_t i = 0; i < kEight; ++i) distances[i] = SizeOf(distances[i]);
    constexpr Float kKept(0.95F);
    around.ways = around.ways * kKept +
                  distances * (quantizer * Float(k == 0 ? 0.25F : 1.0F));
    around.ways_weight = around.ways_weight * kKept + Float(1.0F);

    Float whole_number = number * quantizer;
    if (value != 0) {
      around.values[v][u] = whole_number;
      constexpr Eight kEdge = kAtEdge<Float>;
      constexpr Eight kLine = kLineAtEdge<Float>;
      auto less = [&](Float &from, Float edge) {
        from = from - whole_number * edge;
      };
      less(around.left_edge[v], kEdge[u]);
      less(around.above_edge[u], kEdge[v]);
      less(around.left_line[v], kLine[u]);
      less(around.above_line[u], kLine[v]);
    }
    if (k == 0) return;
    around.late =
        around.late * Float(0.7F) + Float(0.3F) * SizeOf(whole_number);
    around.sum += static_cast<uint32_t>(std::abs(value));
    if (value != 0) {
      ++around.nonzeros;
      around.zeros = 0;
    } else {
      ++around.zeros;
    }
    if (k == kSide) {
      AddSlope(At(around.values, 1), At(around.values, kSide), Float(2.0F),
               around);
      around.slope = SlopeOf(around);
    }
  }

  // What is known of a block after it. `errors` is as in Known.
  static Known KnownOf(const Around &around, const BlockFloats<Float> &errors) {
    return {.errors = errors,
            .ways = around.ways *
                    (Float(1.0F) / (around.ways_weight + Float(1e-3F)))};
  }

 private:
  static constexpr JpegBlock kNoBlock = {};
  static constexpr Known kNoneKnown = {};

  Around LookAround(const JpegMcuRow &row, size_t index, uint32_t x,
                    uint32_t y) const {
    Around around;
    const Plane &plane = planes_[index];
    const std::vector<JpegBlock> &blocks = row.blocks[index];
    around.kind = static_cast<uint32_t>(std::min(index, kKinds - 1));
    around.plane = &plane;
    around.has_left = x > 0;
    around.has_above = y > 0 || !is_first_;
    size_t place = size_t{y} * plane.across + x;
    around.left = x > 0 ? &blocks[place - 1] : &kNoBlock;
    around.left_known =
        x > 0 ? &plane.known[place + plane.across - 1] : &kNoneKnown;
    around.above = around.corner = around.next_above = &kNoBlock;
    around.above_known = around.next_above_known = &kNoneKnown;
    if (around.has_above) {
      std::span<const JpegBlock> above =
          y > 0 ? std::span(blocks).subspan(place - x - plane.across,
                                            plane.across)
                : std::span(plane.above);
      around.above = &above[x];
      around.above_known = &plane.known[place];
      if (x > 0) around.corner = &above[x - 1];
      if (x + 1 < plane.across) {
        around.next_above = &above[x + 1];
        around.next_above_known = &plane.known[place + 1];
      }
    }

    around.before = &kNoBlock;
    if (index > 0) {
      const JpegComponent &own = layout_.components[index];
      const JpegComponent &first = layout_.components[0];
      uint32_t across = std::max(first.across / own.across, 1U);
      uint32_t down = std::max(first.down / own.down, 1U);
      for (uint32_t j = 0; j < down; ++j) {
        for (uint32_t i = 0; i < across; ++i) {
          size_t at =
              size_t{y * first.down / own.down + j} * planes_[0].across +
              x * first.across / own.across + i;
          const JpegBlock &block = row.blocks[0][at];
          for (size_t k = 0; k < kJpegBlock; ++k) around.first[k] += block[k];
        }
      }
      if (index == 2) {
        const JpegComponent &before = layout_.components[1];
        size_t at = size_t{y * before.down / own.down} * planes_[1].across +
                    x * before.across / own.across;
        around.before = &row.blocks[1][at];
      }
    }

    around.left_over[kJpegBlock] = 0;
    for (size_t z = kJpegBlock; z-- > 0;) {
      size_t k = kJpegZigzag[z];
      around.left_over[z] = static_cast<uint8_t>(
          around.left_over[z + 1] + ((*around.left)[k] != 0 ? 1 : 0) +
          ((*around.above)[k] != 0 ? 1 : 0));
    }
    FindEdges(around);
    around.ways =
        (around.left_known->ways + around.above_known->ways) * Float(0.25F);
    return around;
  }

  static void FindEdges(Around &around) {
    constexpr Eight kEdge = OtherEdge(kAtEdge<Float>);
    constexpr Eight kLine = OtherEdge(kLineAtEdge<Float>);
    for (size_t v = 0; v < kSide; ++v) {
      Eight left;
      Eight above;
      for (size_t u = 0; u < kSide; ++u) {
        size_t k = v * kSide + u;
        left[u] = Whole<Float>((*around.left)[k]) * around.plane->quantizers[k];
        above[u] =
            Whole<Float>((*around.above)[k]) * around.plane->quantizers[k];
      }
      around.left_values[v] = left;
      around.above_values[v] = above;
      around.left_edge[v] = (left * kEdge).Sum();
      around.left_line[v] = (left * kLine).Sum();
      around.above_edge = around.above_edge + above * kEdge[v];
      around.above_line = around.above_line + above * kLine[v];
    }
    for (const auto *values : {&around.left_values, &around.above_values}) {
      AddSlope(At(*values, 1), At(*values, kSide), Float(1.0F), around);
    }
    around.slope = SlopeOf(around);
  }

  static void AddSlope(Float across, Float down, Float weight, Around &around) {
    around.product = around.product + weight * (across * down);
    around.across = around.across + weight * (across * across);
    around.down = around.down + weight * (down * down);
  }
  static size_t SlopeOf(const Around &around) {
    Float all = around.across + around.down;
    if (!(Float(256.0F) < all)) return 0;
    if (Float(0.15F) * all < SizeOf(around.product)) {
      return around.product < Float() ? 2 : 1;
    }
    return around.down < around.across ? 3 : 4;
  }

  const JpegLayout layout_;
  std::vector<Plane> planes_;
  bool is_first_ = true;
};

}  // namespace refold

#endif  // REFOLD_JPEG_AROUND_H_
