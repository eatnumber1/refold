// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coder's parts are proven or tried with all values: the range of its bits
// (coder_range_proof.cc), what is learned from a bit (fast_step_count_proof.cc
// and fast_step_test.cc) and its plain bits (plain_bits_proof.cc). A proof of
// the whole was not begun: it is an induction over streams of any length, whose
// state has all cells and weights and two vectors that grow, and crux-llvm runs
// no vector without a bound. So here is what the parts don't show: that they
// are put together rightly, that damaged bytes do no harm, how much is saved,
// and that the bytes stay the same.
#include "refold/fast_coder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
#include <span>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/fast_step.h"

namespace refold {
namespace {

using ::testing::Lt;
using ::testing::SizeIs;

struct Choice {
  enum class Method { kOne, kThree, kPlain } method = Method::kOne;
  uint32_t value = 0;
  // Of plain bits, how many they are.
  uint32_t count = 0;
  std::array<uint32_t, 3> cells = {};
  uint32_t weights = 0;
};

template <bool kReads>
class Chooser {
 public:
  template <typename... Bytes>
  explicit Chooser(Bytes... bytes) : coder(bytes...) {}

  uint32_t Code(uint32_t value, const Choice &choice) {
    switch (choice.method) {
      case Choice::Method::kOne:
        return coder.Bit(value != 0, singles_[choice.cells[0]]) ? 1 : 0;
      case Choice::Method::kThree:
        return coder.Bit(
                   value != 0,
                   {&cells_[choice.cells[0]], &cells_[100 + choice.cells[1]],
                    &cells_[200 + choice.cells[2]]},
                   weights_[choice.weights])
                   ? 1
                   : 0;
      case Choice::Method::kPlain:
        return coder.Plain(value, choice.count);
    }
  }

  FastCoder<kReads> coder;

 private:
  std::array<SingleCell, 100> singles_;
  std::array<FastCell, 300> cells_;
  std::array<FastWeights, 4> weights_;
};

std::vector<Choice> RandomChoices(std::mt19937 &random, size_t count) {
  std::vector<Choice> choices(count);
  for (Choice &choice : choices) {
    for (uint32_t &cell : choice.cells) {
      cell = static_cast<uint32_t>(random() % 100);
    }
    choice.weights = static_cast<uint32_t>(random() % 4);
    // It hangs on a context, but not always.
    choice.value = random() % 20 == 0 ? 1 : choice.cells[0] % 2;
    switch (random() % 4) {
      case 0:
        choice.method = Choice::Method::kPlain;
        choice.count = static_cast<uint32_t>(random() % (PlainBits::kMost + 1));
        choice.value =
            static_cast<uint32_t>(random()) & ((1U << choice.count) - 1);
        break;
      case 1:
        choice.method = Choice::Method::kOne;
        break;
      default:
        choice.method = Choice::Method::kThree;
        break;
    }
  }
  return choices;
}

std::vector<uint8_t> Written(const std::vector<Choice> &choices) {
  Chooser<false> writer;
  for (const Choice &choice : choices) {
    EXPECT_EQ(writer.Code(choice.value, choice), choice.value);
  }
  return writer.coder.Finish();
}

TEST(FastCoderTest, ReadsWhatItWrote) {
  std::mt19937 random(1);
  std::vector<size_t> counts(100);
  std::iota(counts.begin(), counts.end(), 0);
  counts.push_back(50'000);
  for (size_t count : counts) {
    std::vector<Choice> choices = RandomChoices(random, count);
    std::vector<uint8_t> bytes = Written(choices);
    Chooser<true> reader{std::span<const uint8_t>(bytes)};
    for (const Choice &choice : choices) {
      // It does not look at what it is given.
      ASSERT_EQ(reader.Code(~choice.value, choice), choice.value) << count;
    }
  }
}

// What is above the lowest `count` bits is neither written nor given back.
TEST(FastCoderTest, TakesOnlyAsManyPlainBitsAsItIsTold) {
  FastWriter writer;
  EXPECT_EQ(writer.Plain(1, 3), 1U);
  EXPECT_EQ(writer.Plain(0xF5, 4), 5U);
  std::vector<uint8_t> bytes = writer.Finish();
  FastReader reader(bytes);
  EXPECT_EQ(reader.Plain(0, 3), 1U);
  EXPECT_EQ(reader.Plain(0, 4), 5U);
}

TEST(FastCoderTest, ACellInTwoPlacesLearnsOnce) {
  FastWriter writer;
  FastCell twice;
  FastCell once;
  FastWeights weights;
  for (uint32_t i = 1; i <= 10; ++i) {
    writer.Bit(i % 3 == 0, {&twice, &twice, &once}, weights);
    EXPECT_EQ(twice.count(), i);
    EXPECT_EQ(twice.bits(), once.bits());
  }
}

// So that weights and cells come to their limits, and are then wrong.
TEST(FastCoderTest, ReadsWhatNeverChangesAndThenDoes) {
  constexpr int kBits = 60'000;
  auto choice_at = [](int i) {
    return Choice{.method = i % 3 == 0 ? Choice::Method::kOne
                                       : Choice::Method::kThree,
                  .value = i < kBits / 2 || i % 2 == 0 ? 1U : 0U};
  };
  std::vector<Choice> choices;
  for (int i = 0; i < kBits; ++i) choices.push_back(choice_at(i));
  std::vector<uint8_t> bytes = Written(choices);
  Chooser<true> reader{std::span<const uint8_t>(bytes)};
  for (const Choice &choice : choices) {
    ASSERT_EQ(reader.Code(0, choice), choice.value);
  }
}

TEST(FastCoderTest, WhatCanBeForeseenCostsLittle) {
  std::mt19937 random(1);
  constexpr size_t kBits = 100'000;
  std::vector<Choice> choices = RandomChoices(random, kBits);
  for (Choice &choice : choices) {
    choice.method = Choice::Method::kThree;
    choice.value = choice.cells[1] % 3 == 0 ? 1 : 0;
  }
  // A twentieth of a bit each.
  EXPECT_THAT(Written(choices), SizeIs(Lt(kBits / 20 / 8)));
}

TEST(FastCoderTest, WhatCannotCostsNotMuchMore) {
  std::mt19937 random(1);
  constexpr size_t kBits = 100'000;
  std::vector<Choice> choices = RandomChoices(random, kBits);
  for (Choice &choice : choices) {
    choice.method = random() % 2 == 0 ? Choice::Method::kOne
                                      : Choice::Method::kThree;
    choice.value = static_cast<uint32_t>(random() % 2);
  }
  EXPECT_THAT(Written(choices), SizeIs(Lt(kBits * 103 / 100 / 8)));
}

TEST(FastCoderTest, ReadsAnyBytes) {
  std::mt19937 random(1);
  for (int i = 0; i < 20; ++i) {
    std::vector<uint8_t> bytes(random() % 300);
    for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
    Chooser<true> reader{std::span<const uint8_t>(bytes)};
    for (const Choice &choice : RandomChoices(random, 2'000)) {
      uint32_t value = reader.Code(0, choice);
      if (choice.method == Choice::Method::kPlain) {
        ASSERT_LT(value, 1U << choice.count);
      }
    }
  }
}

// Stored data depends on these. If they differ, whoever uses the coder needs a
// new version of a format, and the old coder stays.
TEST(FastCoderTest, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  std::vector<uint8_t> bytes = Written(RandomChoices(random, 200'000));
  uint32_t sum = 0;
  for (uint8_t byte : bytes) sum = (sum ^ byte) * 0x0100'0193U;
  EXPECT_THAT(bytes, SizeIs(52'892U));
  EXPECT_EQ(sum, 342'328'800U);
}

}  // namespace
}  // namespace refold
