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
#include "refold/jpeg_around.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_coder.h"
#include "refold/jpeg_solver.h"

namespace refold {
namespace {

template <class Float>
Float Larger(Float one, Float other) {
  return one < other ? other : one;
}
template <class Float>
Float Smaller(Float one, Float other) {
  return one < other ? one : other;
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

// Which of the frequencies are alike, by their place in the zigzag.
constexpr std::array<uint8_t, kJpegBlock> kBands = {
    0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 6,
    6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8};
constexpr uint32_t kBandCount = 9;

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
      : surroundings_(layout), coder_(arguments...) {
    for (SizeWeights &weights : size_weights_) weights = kFirstSizeWeights;
  }

  bool Code(JpegMcuRow &row, uint64_t &numbers_left) {
    bool is_whole = true;
    surroundings_.ForEachBlock(row, [&](JpegBlock &block, Around &around) {
      return CodeBlock(block, around, numbers_left, is_whole);
    });
    return is_whole;
  }

  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  using Eight = EightFloats<Float>;
  using Surroundings = JpegSurroundings<Float>;
  using Around = typename Surroundings::Around;
  using Known = typename Surroundings::Known;
  using Solver = JpegSolver<Float>;
  using Inputs = typename Solver::Inputs;
  using Coder = JpegCoder<Float>;

  // The weights of logarithms of the inputs of Around::sizes.
  using SizeWeights = std::array<Eight, 2>;
  static constexpr SizeWeights kFirstSizeWeights = {
      Eight{{Float(0.12F), Float(0.12F), Float(0.12F), Float(), Float(),
             Float(), Float(0.1F), Float(0.1F)}},
      Eight{{Float(0.1F), Float(), Float(0.15F), Float(), Float(), Float(),
             Float(0.15F), Float(0.15F)}}};

  struct Foreseen : Surroundings::Foreseen {
    Float mean;
    Inputs size_logarithms;
    // How far off it will be, in two ways.
    Float solved_size;
    Float size;
  };

  Foreseen Foresee(const Around &around, size_t k) const {
    Foreseen foreseen;
    Surroundings::ForeseeInputs(around, k, foreseen);
    Float whole = Surroundings::WholeOf(k);
    size_t place = around.kind * kJpegBlock + k;
    auto solved = [&](const Solver &solver) {
      return Clamped(solver.Foresee(foreseen.inputs) * whole, Float(-2040.0F),
                     Float(2040.0F));
    };
    Float by_all = solved(solvers_[place]);
    Float by_slope = solved(slope_solvers_[place * kSlopes + around.slope]);
    foreseen.mean = Float(0.6F) * by_all + Float(0.4F) * by_slope;
    Surroundings::ForeseeBlend(around, k, by_all, by_slope, foreseen);
    Surroundings::ForeseeSizes(
        around, k, foreseen.mean,
        SizeAround(around.left_values, k) + SizeAround(around.above_values, k),
        foreseen);

    const Solver &sizer = size_solvers_[place];
    Float size = Clamped(
        sizer.learned() < 8 ? Float(1.0F) : sizer.Foresee(foreseen.sizes),
        Float(0.03F), Float(300.0F));
    foreseen.solved_size = size * whole;
    Inputs &logarithms = foreseen.size_logarithms;
    logarithms = foreseen.sizes;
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
      sum = sum + SizeOf(Surroundings::At(block, at));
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

  Known CodeBlock(JpegBlock &block, Around &around, uint64_t &numbers_left,
                  bool &is_whole) {
    BlockFloats<Float> errors = {};
    // When it reads, nothing of the block is known.
    size_t last = coder_.reads() ? 0 : LastJpegNumber(block);
    bool may_end = true;
    for (size_t z = 0; z < kJpegBlock; ++z) {
      size_t k = kJpegZigzag[z];
      Foreseen foreseen = Foresee(around, k);
      NumberCoder number(coder_, around, foreseen, z);
      bool is_end = z > 0 && may_end && number.IsEnd(z > last);
      if (!is_end && numbers_left == 0) is_whole = false;
      if (is_end || numbers_left == 0) {
        EndJpegBlock(block, z);
        break;
      }
      --numbers_left;
      int32_t value = number.Code(block[k]);
      block[k] = static_cast<int16_t>(value);
      may_end = z == 0 || value != 0;
      Learn(around, foreseen, errors, k, value);
    }
    return Surroundings::KnownOf(around, errors);
  }

  void Learn(Around &around, const Foreseen &foreseen,
             BlockFloats<Float> &errors, size_t k, int32_t value) {
    size_t place = around.kind * kJpegBlock + k;
    Float part = Surroundings::PartOf(k);
    Float number = Whole<Float>(value);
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
    errors[k / kSide][k % kSide] = error;
    Surroundings::Take(foreseen, k, value, around);
  }

  Surroundings surroundings_;
  JpegCoder<Float> coder_;
  // Of each kind of component and place in the block.
  static constexpr size_t kPlaces = kKinds * kJpegBlock;
  std::vector<Solver> solvers_ = std::vector<Solver>(kPlaces);
  std::vector<Solver> slope_solvers_ = std::vector<Solver>(kPlaces * kSlopes);
  std::vector<Solver> size_solvers_ = std::vector<Solver>(kPlaces);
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
bool JpegModel<Float>::Code(JpegMcuRow &row, uint64_t &numbers_left) {
  return impl_->Code(row, numbers_left);
}

template <class Float>
std::vector<uint8_t> JpegModel<Float>::Finish() {
  return impl_->Finish();
}

template class JpegModel<ExactFloat>;
template class JpegModel<SoftFloat>;

}  // namespace refold
