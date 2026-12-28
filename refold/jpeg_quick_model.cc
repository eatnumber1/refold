// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_quick_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "refold/eight_floats.h"
#include "refold/exact_float.h"
#include "refold/jpeg_around.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_quick_coder.h"
#include "refold/jpeg_quick_number.h"
#include "refold/jpeg_solver.h"

namespace refold {
namespace {

// About the logarithm of `value` to the base 2: it is right where that is
// whole, and between them the line that joins them. `value` is from 2^-126 on.
template <class Float>
Float LineLogarithm(Float value) {
  constexpr Float kPerBit(1.0F / (1 << 14));
  return FromWhole<Float>(static_cast<int32_t>(value.bits() >> 9)) * kPerBit -
         Float(127.0F);
}
// The other way round, for -126 to 127.
template <class Float>
Float LinePower(Float logarithm) {
  constexpr Float kBits(1 << 14);
  int32_t bits = Nearest((logarithm + Float(127.0F)) * kBits);
  return Float::FromBits(static_cast<uint32_t>(bits) << 9);
}

// Of a number from 2^-126 on: four steps for each time that it doubles, 0 at
// 2^`first`.
template <class Float>
int32_t StepsFrom(Float value, int32_t first) {
  return static_cast<int32_t>(value.bits() >> 21) - (127 + first) * 4;
}
// A size as one of 32 steps. Below 1/16 all are nearly the same.
template <class Float>
uint32_t StepOf(Float size) {
  size = size < Float() ? Float() : size;
  return static_cast<uint32_t>(
      std::min(StepsFrom(size + Float(1.0F / 16), -4), 31));
}

uint32_t Around0(int32_t value, int32_t most) {
  return static_cast<uint32_t>(std::clamp(value, -most, most) + most);
}

// Which of the frequencies are alike, by their place in the zigzag.
constexpr std::array<uint8_t, kJpegBlock> kBands = {
    0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 6,
    6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8};
constexpr uint32_t kBandCount = 9;
static_assert(kKinds * kBandCount <= JpegQuickCoder::kSets);

// Those of one kind of component.
constexpr uint32_t kDigitsOfKind = 1 << 12;
static_assert(kJpegDigitContexts <= kDigitsOfKind);

// The first number of a block is coded as how far it is from what was foreseen,
// which is at most kJpegLimit.
static_assert(2 * kJpegLimit - 1 <= kMostQuickNumber);
static_assert(static_cast<uint32_t>(JpegQuickNode::kEnd) <=
              JpegQuickCoder::kNodes);
static_assert(kKinds * size_t{kDigitsOfKind} <= JpegQuickCoder::kDigits);

}  // namespace

template <class Float>
class JpegQuickModel<Float>::Impl {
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
  using Coder = JpegQuickCoder;

  // The weights of logarithms of Foreseen::sizes.
  using SizeWeights = std::array<Eight, 2>;
  static constexpr SizeWeights kFirstSizeWeights = {
      Eight{{Float(0.12F), Float(0.12F), Float(0.12F), Float(), Float(),
             Float(), Float(0.1F), Float(0.1F)}},
      Eight{{Float(0.1F), Float(), Float(0.15F), Float(), Float(), Float(),
             Float(0.15F), Float(0.15F)}}};

  struct Foreseen : Surroundings::Foreseen {
    Float mean;
    Inputs size_logarithms;
    // How far off it will be.
    Float size;
  };

  // How large the numbers next to each place are, without the first, in the
  // blocks to the left and above together.
  static BlockFloats<Float> SizesAround(const Around &around) {
    // With a border of zeros.
    std::array<std::array<Float, kSide + 2>, kSide + 2> sizes = {};
    for (size_t v = 0; v < kSide; ++v) {
      for (size_t u = 0; u < kSide; ++u) {
        sizes[v + 1][u + 1] = SizeOf(around.left_values[v][u]) +
                              SizeOf(around.above_values[v][u]);
      }
    }
    sizes[1][1] = Float();
    constexpr Eight kInside = {{Float(1.0F / 3), Float(0.25F), Float(0.25F),
                                Float(0.25F), Float(0.25F), Float(0.25F),
                                Float(0.25F), Float(1.0F / 3)}};
    constexpr Eight kEdge = {{Float(0.5F), Float(1.0F / 3), Float(1.0F / 3),
                              Float(1.0F / 3), Float(1.0F / 3), Float(1.0F / 3),
                              Float(1.0F / 3), Float(0.5F)}};
    BlockFloats<Float> means;
    for (size_t v = 0; v < kSide; ++v) {
      Eight sum = Eight::Of([&](size_t u) {
        return (sizes[v][u + 1] + sizes[v + 2][u + 1]) +
               (sizes[v + 1][u] + sizes[v + 1][u + 2]);
      });
      means[v] = sum * (v == 0 || v == kSide - 1 ? kEdge : kInside);
    }
    return means;
  }

  Foreseen Foresee(const Around &around, Float size_around, size_t k) const {
    Foreseen foreseen;
    Surroundings::ForeseeInputs(around, k, foreseen);
    size_t place = around.kind * kJpegBlock + k;
    Float whole = Surroundings::WholeOf(k);
    foreseen.mean = Clamped(solvers_[place].Foresee(foreseen.inputs) * whole,
                            Float(-2040.0F), Float(2040.0F));
    // It counts twice there.
    Surroundings::ForeseeBlend(around, k, foreseen.mean, foreseen.mean,
                               foreseen);
    Surroundings::ForeseeSizes(around, k, foreseen.mean, size_around, foreseen);

    Inputs &logarithms = foreseen.size_logarithms;
    for (size_t i = 0; i < 2; ++i) {
      logarithms[i] = Eight::Of([&](size_t j) {
        return LineLogarithm(foreseen.sizes[i][j] + Float(0.15F)) * Float(0.5F);
      });
    }
    logarithms[1][kEight - 1] = Float(0.5F);
    const SizeWeights &weights = size_weights_[place];
    Float logarithm =
        (logarithms[0] * weights[0] + logarithms[1] * weights[1]).Sum() *
        Float(2.0F);
    foreseen.size = Clamped(
        LinePower(Clamped(logarithm, Float(-6.0F), Float(10.0F))) * whole,
        Float(0.03F), Float(400.0F));
    return foreseen;
  }

  // Codes one number.
  class NumberCoder;

  Known CodeBlock(JpegBlock &block, Around &around, uint64_t &numbers_left,
                  bool &is_whole) {
    BlockFloats<Float> errors = {};
    BlockFloats<Float> sizes_around = SizesAround(around);
    // When it reads, nothing of the block is known.
    size_t last = coder_.reads() ? 0 : LastJpegNumber(block);
    bool may_end = true;
    for (size_t z = 0; z < kJpegBlock; ++z) {
      size_t k = kJpegZigzag[z];
      Foreseen foreseen = Foresee(around, Surroundings::At(sizes_around, k), k);
      int32_t base = z == 0 ? Nearest(foreseen.blend) : 0;
      NumberCoder number(coder_, around, foreseen, z, base);
      bool is_end = z > 0 && may_end && number.IsEnd(z > last);
      if (!is_end && numbers_left == 0) is_whole = false;
      if (is_end || numbers_left == 0) {
        EndJpegBlock(block, z);
        break;
      }
      --numbers_left;
      // Only damage goes beyond.
      int32_t value = std::clamp(base + number.Code(block[k] - base),
                                 1 - kJpegLimit, kJpegLimit - 1);
      block[k] = static_cast<int16_t>(value);
      may_end = z == 0 || value != 0;
      errors[k / kSide][k % kSide] = Learn(around, foreseen, k, value);
      Surroundings::Take(foreseen, k, value, around);
    }
    return Surroundings::KnownOf(around, errors);
  }

  // Returns how far off it was.
  Float Learn(const Around &around, const Foreseen &foreseen, size_t k,
              int32_t value) {
    size_t place = around.kind * kJpegBlock + k;
    Float number = Whole<Float>(value);
    Float error = SizeOf(number - foreseen.mean);
    Solver &solver = solvers_[place];
    // Later on, only from every fourth or so, as this takes long.
    random_ = random_ * 1'664'525 + 1'013'904'223;
    if (solver.learned() < 200 || (random_ >> 16) % 4 == 0) {
      Float target = Clamped(number * Surroundings::PartOf(k), Float(-400.0F),
                             Float(400.0F));
      solver.Learn(foreseen.inputs, target, Float(0.9995F));
    }
    Float ratio = error / foreseen.size;
    Float step = Float(0.003F) *
                 ((ratio < Float(4.0F) ? ratio : Float(4.0F)) - Float(1.0F));
    for (size_t i = 0; i < 2; ++i) {
      size_weights_[place][i] =
          Clamped(size_weights_[place][i] + foreseen.size_logarithms[i] * step,
                  Float(-16.0F), Float(16.0F));
    }
    return error;
  }

  Surroundings surroundings_;
  Coder coder_;
  // Of each kind of component and place in the block.
  static constexpr size_t kPlaces = kKinds * kJpegBlock;
  std::vector<Solver> solvers_ = std::vector<Solver>(kPlaces);
  std::vector<SizeWeights> size_weights_ = std::vector<SizeWeights>(kPlaces);
  uint32_t random_ = 0;
};

template <class Float>
class JpegQuickModel<Float>::Impl::NumberCoder {
 public:
  // The number less `base` will be coded.
  NumberCoder(Coder &coder, const Around &around, const Foreseen &foreseen,
              size_t z, int32_t base)
      : coder_(coder), kind_(around.kind) {
    auto k = static_cast<uint32_t>(kJpegZigzag[z]);
    uint32_t place = kind_ * uint32_t{kJpegBlock} + k;
    Float from = Whole<Float>(base);
    Float blend = foreseen.blend - from;
    is_negative_ = blend < Float();
    // Where something says the number to be, on the side of `blend`.
    auto at = [&](Float mean, uint32_t other) {
      if (is_negative_) mean = Float() - mean;
      Float size = SizeOf(mean) * Float(4.0F);
      int32_t steps = size < Float(12.0F)
                          ? Nearest(size)
                          : std::min(StepsFrom(size, 0) - 2, 31);
      if (mean < Float()) steps = -steps;
      return kind_ | static_cast<uint32_t>(steps + 32) << 2 | other << 8 |
             1U << 20;
    };
    uint32_t size = StepOf(foreseen.size);
    Float inverse = around.plane->inverses[k];
    auto quantizer =
        static_cast<uint32_t>(std::bit_width(static_cast<uint32_t>(
                                  Nearest(around.plane->quantizers[k]))) -
                              1 + (k == 0 ? 16 : 0));
    const Eight &sizes = foreseen.sizes[0];
    rows_ = coder_.RowsOf(
        {at(foreseen.mean - from, quantizer),
         at(blend, StepOf(foreseen.best_error)),
         at(foreseen.ways[1] - from, size), at(blend, quantizer),
         place | std::min(StepOf(sizes[2]), 15U) << 8 | StepOf(sizes[3]) << 13,
         place | Around0(around.first[k], 7) << 8 |
             Around0((*around.before)[k], 7) << 12 |
             (is_negative_ ? 1U << 16 : 0)});
    sets_ = {.weights = {kind_ * kBandCount + kBands[z],
                         StepOf(around.late * inverse)},
             .correction = size + (kind_ == 0 ? 0 : 32)};
  }

  // Whether this number and all after it are 0.
  bool IsEnd(bool value) { return Bit(value, JpegQuickNode::kIsEnd); }

  int32_t Code(int32_t value) {
    return CodeQuickNumber(value, is_negative_, *this);
  }

  // For CodeQuickNumber().
  bool Bit(bool bit, JpegQuickNode node) {
    return coder_.Bit(bit, static_cast<uint32_t>(node), rows_, sets_);
  }
  void SetDigits(uint32_t count) { rows_ = coder_.PartOf(rows_, count); }
  bool Digit(bool bit, uint32_t context) {
    return coder_.Digit(bit, kind_ * kDigitsOfKind + context);
  }

 private:
  Coder &coder_;
  uint32_t kind_;
  // Whether it is foreseen to be so.
  bool is_negative_ = false;
  typename Coder::Rows rows_;
  typename Coder::Sets sets_;
};

template <class Float>
JpegQuickModel<Float>::JpegQuickModel(const JpegLayout &layout,
                                      uint32_t table_bits)
    : impl_(std::make_unique<Impl>(layout, table_bits)) {}

template <class Float>
JpegQuickModel<Float>::JpegQuickModel(const JpegLayout &layout,
                                      uint32_t table_bits,
                                      std::span<const uint8_t> bytes)
    : impl_(std::make_unique<Impl>(layout, table_bits, bytes)) {}

template <class Float>
JpegQuickModel<Float>::~JpegQuickModel() = default;

template <class Float>
bool JpegQuickModel<Float>::Code(JpegMcuRow &row, uint64_t &numbers_left) {
  return impl_->Code(row, numbers_left);
}

template <class Float>
std::vector<uint8_t> JpegQuickModel<Float>::Finish() {
  return impl_->Finish();
}

template class JpegQuickModel<ExactFloat>;
template class JpegQuickModel<SoftFloat>;

}  // namespace refold
