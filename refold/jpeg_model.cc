// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include "refold/eight_floats.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_coder.h"

namespace refold {
namespace {

// Two components of colour are told apart, and what is beyond them is taken for
// the second.
constexpr size_t kKinds = 3;

// The numbers of a block are those of eight rows, and so are what is kept of
// each.
constexpr size_t kSide = 8;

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
Float Larger(Float one, Float other) {
  return one < other ? other : one;
}
template <class Float>
Float Smaller(Float one, Float other) {
  return one < other ? one : other;
}
template <class Float>
Float SizeOf(Float value) {
  return value < Float() ? Float() - value : value;
}

// A size as one of 32 steps, three for each time that it doubles. Below 1/16
// all are the same.
template <class Float>
uint32_t StepOf(Float size) {
  constexpr Float kLeast(1.0F / 16);
  uint32_t bits = (Larger(size, Float()) + kLeast).bits() - kLeast.bits();
  return std::min((bits >> 20) * 3 / 8 + 1, 31U);
}

// `value` rounded, and from 0 to twice `most`, which stands for 0 or more.
template <class Float>
uint32_t Rounded(Float value, int32_t most) {
  Float limit = FromWhole<Float>(most);
  return static_cast<uint32_t>(Nearest(Clamped(value, Float() - limit, limit)) +
                               most);
}

template <class Float>
Float Whole(int32_t value) {
  return FromWhole<Float>(value);
}

// Foresees a number as the sum of sixteen others, each times a weight: those
// weights that would have been best for the numbers so far, where the latest
// count most.
//
// What it says has to be clamped before anything else is done with it, as it
// may be no number.
template <class Float>
class Solver {
 public:
  using Inputs = std::array<EightFloats<Float>, 2>;

  Solver() {
    for (size_t i = 0; i < kInputs; ++i) {
      products_[i][i / kEight][i % kEight] = Float(2.0F);
    }
  }

  uint32_t learned() const { return learned_; }
  Float Foresee(const Inputs &inputs) const {
    return (inputs[0] * weights_[0] + inputs[1] * weights_[1]).Sum();
  }
  // All that was learned before counts `keep` times as much from now on.
  void Learn(const Inputs &inputs, Float value, Float keep) {
    for (size_t j = 0; j < 2; ++j) {
      values_[j] = values_[j] * keep + inputs[j] * value;
    }
    for (size_t i = 0; i < kInputs; ++i) {
      Float input = inputs[i / kEight][i % kEight];
      // Those beyond i are not used.
      for (size_t j = 0; j <= i / kEight; ++j) {
        products_[i][j] = products_[i][j] * keep + inputs[j] * input;
      }
    }
    // To solve takes long, and changes little later on.
    ++learned_;
    if (learned_ % (learned_ < 256 ? 8 : learned_ < 2048 ? 32 : 128) == 0)
      Solve();
  }

 private:
  static constexpr size_t kInputs = 2 * kEight;
  using Row = std::array<EightFloats<Float>, 2>;

  static Float At(const Row &row, size_t i) {
    return row[i / kEight][i % kEight];
  }

  // By the factors of Cholesky: products_ = factors * its mirror image.
  void Solve() {
    std::array<std::array<Float, kInputs>, kInputs> factors;
    std::array<Float, kInputs> inverses;
    for (size_t i = 0; i < kInputs; ++i) {
      for (size_t j = 0; j < i; ++j) {
        Float rest = At(products_[i], j);
        for (size_t k = 0; k < j; ++k) {
          rest = rest - factors[i][k] * factors[j][k];
        }
        factors[i][j] = rest * inverses[j];
      }
      // A little more than there is, so that inputs that say the same have
      // small weights and not large ones that cancel out.
      Float rest = At(products_[i], i) * Float(1.002F) + Float(0.3F);
      for (size_t k = 0; k < i; ++k) {
        rest = rest - factors[i][k] * factors[i][k];
      }
      if (!(Float(1e-6F) < rest && rest < Float(1e30F))) return;
      inverses[i] = Float(1.0F) / SquareRoot(rest);
    }
    std::array<Float, kInputs> half;
    for (size_t i = 0; i < kInputs; ++i) {
      Float rest = At(values_, i);
      for (size_t k = 0; k < i; ++k) rest = rest - factors[i][k] * half[k];
      half[i] = rest * inverses[i];
    }
    Row weights;
    for (size_t i = kInputs; i-- > 0;) {
      Float weight = half[i] * inverses[i];
      if (!(Float(-1e9F) < weight && weight < Float(1e9F))) return;
      weights[i / kEight][i % kEight] = weight;
      for (size_t k = 0; k < i; ++k) half[k] = half[k] - factors[i][k] * weight;
    }
    weights_ = weights;
  }

  std::array<Row, kInputs> products_ = {};
  Row values_ = {};
  Row weights_ = {};
  uint32_t learned_ = 0;
};

// Which of the frequencies are alike, by their place in the zigzag.
constexpr std::array<uint8_t, kJpegBlock> kBands = {
    0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 6,
    6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8};
constexpr uint32_t kBandCount = 9;

// Which way the lines in a block go, as far as its two lowest frequencies say.
constexpr size_t kSlopes = 5;

// A number has less than so many bits more than its highest.
constexpr uint32_t kMostBits = 11;
static_assert(kJpegLimit == 1 << (kMostBits + 1));

// What a bit says. The nodes from kDigits on have rows of their own.
enum Node : uint32_t {
  kIsEnd,
  kIsZero,
  kIsPositive,
  kIsLonger,
  // The digits below the highest, the first three by those before them.
  kDigits = 16,
};
static_assert(kIsLonger + kMostBits <= kDigits);

}  // namespace

template <class Float>
class JpegModel<Float>::Impl {
 public:
  template <class... Arguments>
  explicit Impl(const JpegLayout &layout, Arguments... arguments)
      : layout_(layout), coder_(arguments...) {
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
    for (SizeWeights &weights : size_weights_) weights = kFirstSizeWeights;
  }

  void Code(JpegMcuRow &row) {
    for (size_t i = 0; i < planes_.size(); ++i) {
      uint32_t down = layout_.components[i].down;
      for (uint32_t y = 0; y < down; ++y) {
        for (uint32_t x = 0; x < planes_[i].across; ++x)
          CodeBlock(row, i, x, y);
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

  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  using Eight = EightFloats<Float>;
  using Inputs = Solver<Float>::Inputs;
  using Coder = JpegCoder<Float>;

  // The ways in which a number is foreseen, of which the last says 0. The
  // others are unused.
  static constexpr size_t kWays = 6;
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

  // The weights of logarithms of the inputs of Around::sizes.
  using SizeWeights = std::array<Eight, 2>;
  static constexpr SizeWeights kFirstSizeWeights = {
      Eight{{Float(0.12F), Float(0.12F), Float(0.12F), Float(), Float(),
             Float(), Float(0.1F), Float(0.1F)}},
      Eight{{Float(0.1F), Float(), Float(0.15F), Float(), Float(), Float(),
             Float(0.15F), Float(0.15F)}}};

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

  // What is foreseen of a number, in steps of its quantizer.
  struct Foreseen {
    Inputs inputs;
    Eight ways;
    Float mean;
    Float blend;
    size_t best = 0;
    Float best_error;
    Inputs sizes;
    Inputs size_logarithms;
    // How far off it will be, in two ways.
    Float solved_size;
    Float size;
  };

  static constexpr JpegBlock kNoBlock = {};
  static constexpr Known kNoneKnown = {};

  static Float At(const BlockFloats<Float> &block, size_t k) {
    return block[k / kSide][k % kSide];
  }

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

  Foreseen Foresee(const Around &around, size_t k) const {
    size_t u = k % kSide;
    size_t v = k / kSide;
    Float inverse = around.plane->inverses[k];
    // The first number is larger than the others, and learned as an eighth.
    Float part(k == 0 ? 0.125F : 1.0F);
    Float whole(k == 0 ? 8.0F : 1.0F);
    Float half(0.5F);
    Foreseen foreseen;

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
    Inputs &inputs = foreseen.inputs;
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
      eight = Clamped(eight * part, Float(-400.0F), Float(400.0F));
    }

    size_t place = around.kind * kJpegBlock + k;
    auto solved = [&](const Solver<Float> &solver) {
      return Clamped(solver.Foresee(inputs) * whole, Float(-2040.0F),
                     Float(2040.0F));
    };
    Float by_all = solved(solvers_[place]);
    Float by_slope = solved(slope_solvers_[place * kSlopes + around.slope]);
    foreseen.mean = Float(0.6F) * by_all + Float(0.4F) * by_slope;

    // Those that were nearer in this block count more.
    Float by_edges = (by_left + by_above) * half;
    foreseen.ways = {{by_left, by_above, by_edges, by_all, by_slope}};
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

    Inputs &sizes = foreseen.sizes;
    sizes[0] = {{Whole<Float>(std::abs((*around.left)[k]) +
                              std::abs((*around.above)[k])),
                 (SizeAround(around.left_values, k) +
                  SizeAround(around.above_values, k)) *
                     inverse,
                 k == 1 ? Float() : SizeOf(last_across),
                 k == kSide ? Float() : SizeOf(last_down),
                 k == kSide + 1 ? Float() : SizeOf(diagonal),
                 around.late * inverse, SizeOf(first), SizeOf(before)}};
    sizes[1] = {
        {At(around.left_known->errors, k), At(around.above_known->errors, k),
         At(around.next_above_known->errors, k), SizeOf(by_all - by_slope),
         foreseen.best_error, SizeOf(by_left - by_above),
         SizeOf(foreseen.blend - foreseen.mean), whole}};
    for (Eight &eight : sizes) {
      eight = Clamped(eight * part, Float(), Float(400.0F));
    }
    const Solver<Float> &sizer = size_solvers_[place];
    Float size =
        Clamped(sizer.learned() < 8 ? Float(1.0F) : sizer.Foresee(sizes),
                Float(0.03F), Float(300.0F));
    foreseen.solved_size = size * whole;
    Inputs &logarithms = foreseen.size_logarithms;
    logarithms = sizes;
    logarithms[1][kEight - 1] = size;
    for (Eight &eight : logarithms) {
      eight = Logarithm(eight + Float(0.15F)) * Float(0.721347518F);
    }
    const SizeWeights &size_weights = size_weights_[place];
    Float logarithm =
        (logarithms[0] * size_weights[0] + logarithms[1] * size_weights[1])
            .Sum() *
        Float(1.38629436F);
    foreseen.size = Clamped(
        Exponential(Clamped(logarithm, Float(-4.0F), Float(7.0F))) * whole,
        Float(0.03F), Float(400.0F));
    return foreseen;
  }

  // The mean size of the numbers next to a place, without the first.
  static Float SizeAround(const BlockFloats<Float> &block, size_t k) {
    size_t u = k % kSide;
    size_t v = k / kSide;
    Float sum;
    int32_t count = 0;
    auto add = [&](size_t at) {
      sum = sum + SizeOf(At(block, at));
      ++count;
    };
    if (u + 1 < kSide) add(k + 1);
    if (v + 1 < kSide) add(k + kSide);
    if (u > 0 && k != 1) add(k - 1);
    if (v > 0 && k != kSide) add(k - kSide);
    return sum * Float(count == 4 ? 0.25F : count == 3 ? 1.0F / 3 : 0.5F);
  }

  static Coder::Contexts ContextsOf(const Around &around,
                                    const Foreseen &foreseen, size_t z) {
    auto k = static_cast<uint32_t>(kJpegZigzag[z]);
    uint32_t place = around.kind * uint32_t{kJpegBlock} + k;
    const Eight &sizes = foreseen.sizes[0];
    uint32_t size = StepOf(foreseen.solved_size);
    uint32_t blend = Rounded(foreseen.blend * Float(2.0F), 40);
    uint32_t left_over = std::min<uint32_t>(around.left_over[z], 31);
    uint32_t first = Rounded(Whole<Float>(around.first[k]), 7);
    uint32_t before = Rounded(Whole<Float>((*around.before)[k]), 7);
    return {
        place | std::min(StepOf(sizes[2]), 15U) << 8 | StepOf(sizes[3]) << 13,
        place | std::min(around.zeros, 7U) << 8 |
            std::min(around.nonzeros, 31U) << 11,
        place | Rounded(foreseen.ways[0], 15) << 8 |
            Rounded(foreseen.ways[1], 15) << 13,
        place | first << 8 | before << 12,
        place | StepOf(sizes[5]) << 8 | size / 2 << 13,
        place | std::min(around.sum, 63U) << 8 | left_over << 14,
        place | blend << 8 | size / 2 << 15,
        around.kind | blend << 8 | static_cast<uint32_t>(foreseen.best) << 15 |
            StepOf(foreseen.best_error) << 18,
        place | StepOf(foreseen.size) << 8,
    };
  }

  // Codes the numbers of one block, each by the distributions that Foreseen
  // makes.
  class NumberCoder;

  void CodeBlock(JpegMcuRow &row, size_t index, uint32_t x, uint32_t y) {
    Plane &plane = planes_[index];
    JpegBlock &block = row.blocks[index][size_t{y} * plane.across + x];
    Around around = LookAround(row, index, x, y);
    Known known;
    // When it reads, nothing of the block is known.
    size_t last = 0;
    if (!coder_.reads()) {
      for (size_t z = 1; z < kJpegBlock; ++z) {
        if (block[kJpegZigzag[z]] != 0) last = z;
      }
    }
    bool may_end = true;
    for (size_t z = 0; z < kJpegBlock; ++z) {
      size_t k = kJpegZigzag[z];
      Foreseen foreseen = Foresee(around, k);
      NumberCoder number(coder_, around, foreseen, z);
      if (z > 0 && may_end && number.IsEnd(z > last)) {
        for (; z < kJpegBlock; ++z) block[kJpegZigzag[z]] = 0;
        break;
      }
      int32_t value = number.Code(block[k]);
      block[k] = static_cast<int16_t>(value);
      may_end = value != 0;
      Learn(around, foreseen, known, k, value);
    }
    known.ways =
        around.ways * (Float(1.0F) / (around.ways_weight + Float(1e-3F)));
    plane.known[size_t{y + 1} * plane.across + x] = known;
  }

  void Learn(Around &around, const Foreseen &foreseen, Known &known, size_t k,
             int32_t value) {
    size_t u = k % kSide;
    size_t v = k / kSide;
    size_t place = around.kind * kJpegBlock + k;
    Float quantizer = around.plane->quantizers[k];
    Float part(k == 0 ? 0.125F : 1.0F);
    Float number = Whole<Float>(value);
    Eight distances = Eight::All(number) - foreseen.ways;
    for (size_t i = 0; i < kEight; ++i) distances[i] = SizeOf(distances[i]);
    constexpr Float kKept(0.95F);
    around.ways = around.ways * kKept +
                  distances * (quantizer * Float(k == 0 ? 0.25F : 1.0F));
    around.ways_weight = around.ways_weight * kKept + Float(1.0F);

    Float target = Clamped(number * part, Float(-400.0F), Float(400.0F));
    Float error = SizeOf(number - foreseen.mean);
    solvers_[place].Learn(foreseen.inputs, target, Float(0.9995F));
    slope_solvers_[place * kSlopes + around.slope].Learn(foreseen.inputs,
                                                         target, Float(0.995F));
    size_solvers_[place].Learn(
        foreseen.sizes, Smaller(Float(400.0F), error * part), Float(0.9995F));
    Float step = Float(0.003F) *
                 (Smaller(Float(4.0F), error / foreseen.size) - Float(1.0F));
    for (size_t i = 0; i < 2; ++i) {
      size_weights_[place][i] =
          Clamped(size_weights_[place][i] + foreseen.size_logarithms[i] * step,
                  Float(-16.0F), Float(16.0F));
    }
    known.errors[v][u] = error;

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

  const JpegLayout layout_;
  JpegCoder<Float> coder_;
  std::vector<Plane> planes_;
  bool is_first_ = true;
  // Of each kind of component and place in the block.
  static constexpr size_t kPlaces = kKinds * kJpegBlock;
  std::vector<Solver<Float>> solvers_ = std::vector<Solver<Float>>(kPlaces);
  std::vector<Solver<Float>> slope_solvers_ =
      std::vector<Solver<Float>>(kPlaces * kSlopes);
  std::vector<Solver<Float>> size_solvers_ =
      std::vector<Solver<Float>>(kPlaces);
  std::vector<SizeWeights> size_weights_ = std::vector<SizeWeights>(kPlaces);
};

// Each opinion takes the number to be spread around a mean as the logistic
// distribution is, and says how likely each bit of it then is.
template <class Float>
class JpegModel<Float>::Impl::NumberCoder {
 public:
  NumberCoder(Coder &coder, const Around &around, const Foreseen &foreseen,
              size_t z)
      : coder_(coder), contexts_(ContextsOf(around, foreseen, z)) {
    rows_ = coder_.RowsOf(contexts_, 0);
    sets_ = {.kind = around.kind,
             .weights = {around.kind * kBandCount + kBands[z],
                         StepOf(foreseen.solved_size),
                         std::min<uint32_t>(around.left_over[z], 31)},
             .correction = StepOf(foreseen.size)};

    Float least(0.05F);
    // The scale that such a distribution has if it is as far off on average.
    constexpr Float kPerSize(0.62F);
    Float solved = Larger(least, foreseen.solved_size * kPerSize);
    Float other = Larger(least, foreseen.size * kPerSize);
    const Eight &ways = foreseen.ways;
    means_ = Clamped(
        Eight{{foreseen.mean, ways[3], ways[4], foreseen.blend, foreseen.blend,
               foreseen.mean, ways[2], ways[foreseen.best]}},
        Float(-4096.0F), Float(4096.0F));
    Float half(0.5F);
    Eight scales = {{solved, solved, solved, solved,
                     Larger(least, solved * half), other, other,
                     Larger(least, foreseen.best_error * Float(0.6F))}};
    per_scale_ = Eight::All(Float(1.0F)) / scales;
  }

  // Whether this number and all after it are 0.
  bool IsEnd(bool value) {
    return coder_.Bit(value, kIsEnd, rows_, Eight(), sets_);
  }

  int32_t Code(int32_t value) {
    Eight one = Eight::All(Float(1.0F));
    // How much likelier it is to be below a place than beyond it.
    Eight below = Below(-1);
    Eight above = Below(0);
    // The chance of a number up to one place is x / (1 + x), if x is that.
    Eight share = above - below + kLittle;
    Eight negatives = below * (one + above);
    Eight positives = one + below;
    if (Bit(value == 0, kIsZero, share / (negatives + positives))) return 0;
    bool is_positive = Bit(value > 0, kIsPositive, positives / negatives);
    if (!is_positive) {
      means_ = Eight() - means_;
      above = one / below;
    }
    int32_t size = CodeSize(is_positive ? value : -value, above);
    return is_positive ? size : -size;
  }

 private:
  static constexpr Float kLittle = Float(1e-9F);

  bool Bit(bool bit, uint32_t node, const Eight &odds) {
    return coder_.Bit(bit, node, rows_, Logarithm(odds), sets_);
  }
  // Of the place between `value` and the next one.
  Eight Below(int32_t value) const {
    Float place = Whole<Float>(value) + Float(0.5F);
    return Exponential(Clamped((Eight::All(place) - means_) * per_scale_,
                               Float(-40.0F), Float(40.0F)));
  }

  // Codes a number that is not 0, without its sign. `low` is Below(0).
  int32_t CodeSize(int32_t value, Eight low) {
    Eight one = Eight::All(Float(1.0F));
    // How many digits come after the highest.
    auto bits = static_cast<uint32_t>(
        std::bit_width(static_cast<uint32_t>(std::max(value, 1))) - 1);
    Eight high;
    uint32_t count = 0;
    for (; count < kMostBits; ++count) {
      high = Below((2 << count) - 1);
      Eight odds = (one + low) / (high - low + kLittle) + kLittle;
      if (!Bit(count < bits, kIsLonger + count, odds)) break;
      low = high;
    }
    if (count == kMostBits) high = Below((2 << count) - 1);
    if (count == 0) return 1;

    rows_ = coder_.RowsOf(contexts_, count);
    int32_t result = 1;
    for (uint32_t i = count; i-- > 0;) {
      uint32_t done = count - 1 - i;
      Eight middle = Below((result << (i + 1)) + (1 << i) - 1);
      Eight odds = (high - middle + kLittle) * (one + low) /
                   ((middle - low + kLittle) * (one + high));
      uint32_t before = static_cast<uint32_t>(result) & ((1U << done) - 1);
      uint32_t node = done < 3 ? 1U << done | before : 7 + std::min(done, 7U);
      bool bit = Bit((value >> i & 1) != 0, kDigits + node, odds + kLittle);
      result = result * 2 + (bit ? 1 : 0);
      (bit ? low : high) = middle;
    }
    return result;
  }

  Coder &coder_;
  typename Coder::Contexts contexts_;
  typename Coder::Rows rows_;
  typename Coder::Sets sets_;
  Eight means_;
  Eight per_scale_;
};

template <class Float>
JpegModel<Float>::JpegModel(const JpegLayout &layout, uint32_t table_bits)
    : impl_(std::make_unique<Impl>(layout, table_bits)) {}

template <class Float>
JpegModel<Float>::JpegModel(const JpegLayout &layout, uint32_t table_bits,
                            std::span<const uint8_t> bytes)
    : impl_(std::make_unique<Impl>(layout, table_bits, bytes)) {}

template <class Float>
JpegModel<Float>::~JpegModel() = default;

template <class Float>
void JpegModel<Float>::Code(JpegMcuRow &row) {
  impl_->Code(row);
}

template <class Float>
std::vector<uint8_t> JpegModel<Float>::Finish() {
  return impl_->Finish();
}

template class JpegModel<ExactFloat>;
template class JpegModel<SoftFloat>;

}  // namespace refold
