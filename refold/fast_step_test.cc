// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of vectors in FastCoder, with all the values that it can have.
//
// That is as good as a proof, which was tried first, with crux-llvm. It stops
// at vectors: clang leaves elements without a value where a vector is made, and
// crux-llvm refuses those; it has no llvm.sadd.sat of vectors either. Where
// neither was in the way, the product of two unknown vectors took its solver
// more than a minute without an answer.
#include "refold/fast_step.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "gtest/gtest.h"

namespace refold {
namespace {

// What a chance becomes with a bit, by the formula of one number.
uint32_t Learned(uint32_t chance, uint32_t rate, bool bit) {
  return bit ? chance + ((65'535 - chance) * rate >> 16)
             : chance - (chance * rate >> 16);
}

// Each chance with each count that a cell can have.
TEST(FastStepTest, CellsLearnFromEachBit) {
  for (uint32_t count = 0; count <= FastCell::kMostCount; ++count) {
    uint32_t rate = kFastRates[count];
    for (uint32_t chance = 0; chance < 65'536; chance += 4) {
      FourUint32 cells = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        // Both chances get every value that they can have.
        uint32_t fast = (chance + i) * 64 % 65'536;
        cells[i] = (fast | count) << 16 | (chance + i);
      }
      for (bool bit : {false, true}) {
        FourUint32 learned = LearnCells(bit, cells, FourUint32(rate));
        for (size_t i = 0; i < 4; ++i) {
          FastCell before(cells[i]);
          FastCell after(learned[i]);
          ASSERT_EQ(after.slow(), Learned(before.slow(), rate & 0xFFFF, bit));
          // The count is in its lowest bits, where it moves with it.
          ASSERT_EQ(after.fast(),
                    Learned(before.fast() | count, rate >> 16, bit) & 0xFFC0);
          ASSERT_EQ(after.count(), std::min(count + 1, FastCell::kMostCount));
          ASSERT_EQ(after.chance(), (after.slow() + after.fast()) / 2);
        }
      }
    }
  }
}

// Each opinion with each weight. The sum of any four such products fits in 32
// bits.
TEST(FastStepTest, MixesEachOpinionByItsWeight) {
  for (int32_t opinion = -2'048; opinion < 2'048; opinion += 4) {
    FourInt16 opinions = 0;
    for (int32_t i = 0; i < 4; ++i) {
      opinions[i] = static_cast<int16_t>(opinion + i);
    }
    for (int32_t weight = -32'768; weight < 32'768; ++weight) {
      // Each opinion has it alone once, and the others are 1.
      int32_t sum = 0;
      for (int32_t i = 0; i < 4; ++i) {
        FourInt16 weights = int16_t{1};
        weights[i] = static_cast<int16_t>(weight);
        sum += MixFour(opinions, weights);
      }
      ASSERT_EQ(sum, (4 * opinion + 6) * (weight + 3));
    }
  }
}

// Errors that are this far from each other have every force that there is.
constexpr int32_t kNextError = 25;

// How far a weight moves, for each opinion and force.
TEST(FastStepTest, WeightsMoveByOpinionAndError) {
  for (int32_t error = -65'535; error <= 65'535; error += kNextError) {
    int32_t force = error * 10 >> 8;
    for (int32_t opinion = -2'048; opinion < 2'048; opinion += 4) {
      FourInt16 opinions = 0;
      for (int32_t i = 0; i < 4; ++i) {
        opinions[i] = static_cast<int16_t>(opinion + i);
      }
      FourInt16 moved = LearnWeights(opinions, error, FourInt16(int16_t{0}));
      for (int32_t i = 0; i < 4; ++i) {
        int32_t twice = (opinion + i) * 16 * force >> 16;
        ASSERT_EQ(moved[i], (twice >> 1) + (twice & 1));
        ASSERT_LE(moved[i] < 0 ? -moved[i] : moved[i], 640);
      }
    }
  }
}

// Each weight that is near a limit, with each move.
TEST(FastStepTest, WeightsStayAtTheirLimits) {
  FourInt16 opinions = {2'047, -2'048, 2'047, -2'048};
  for (int32_t error = -65'535; error <= 65'535; error += kNextError) {
    FourInt16 moves = LearnWeights(opinions, error, FourInt16(int16_t{0}));
    for (int32_t inside = 0; inside <= 641; ++inside) {
      auto high = static_cast<int16_t>(32'767 - inside);
      auto low = static_cast<int16_t>(-32'768 + inside);
      FourInt16 weights = {high, high, low, low};
      FourInt16 learned = LearnWeights(opinions, error, weights);
      for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(learned[i],
                  std::clamp(weights[i] + moves[i], -32'768, 32'767));
      }
    }
  }
}

}  // namespace
}  // namespace refold
