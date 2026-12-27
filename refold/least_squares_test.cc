// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/least_squares.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/exact_float.h"

namespace refold {
namespace {

using ::testing::Each;
using ::testing::Eq;
using ::testing::FloatNear;

constexpr size_t kInputs = 6;

struct Lesson {
  std::array<float, kInputs> inputs = {};
  float value = 0;
};

template <class Float>
std::array<Float, kInputs> InputsOf(const Lesson &lesson) {
  std::array<Float, kInputs> inputs;
  for (size_t i = 0; i < kInputs; ++i) inputs[i] = Float(lesson.inputs[i]);
  return inputs;
}

float Number(std::mt19937 &random) {
  return static_cast<float>(random() % 2'000) / 100 - 10;
}

// 3 times the second less half of the fifth.
std::vector<Lesson> Lessons(std::mt19937 &random, size_t count) {
  std::vector<Lesson> lessons(count);
  for (Lesson &lesson : lessons) {
    for (float &input : lesson.inputs) input = Number(random);
    lesson.value = 3 * lesson.inputs[1] - lesson.inputs[4] / 2;
  }
  return lessons;
}

// What is foreseen of each before it is learned.
template <class Float>
std::vector<uint32_t> Foreseen(LeastSquares<Float, kInputs> &squares,
                               const std::vector<Lesson> &lessons,
                               float keep = 0.999F) {
  std::vector<uint32_t> foreseen;
  for (const Lesson &lesson : lessons) {
    std::array<Float, kInputs> inputs = InputsOf<Float>(lesson);
    foreseen.push_back(squares.Foresee(inputs).bits());
    squares.Learn(inputs, Float(lesson.value), Float(keep));
  }
  return foreseen;
}

TEST(LeastSquaresTest, FindsWhatANumberIsMadeOf) {
  std::mt19937 random(1);
  LeastSquares<ExactFloat, kInputs> squares;
  std::vector<Lesson> lessons = Lessons(random, 300);
  std::vector<uint32_t> foreseen = Foreseen(squares, lessons);
  // Nothing is known before the first 16.
  EXPECT_THAT(std::vector(foreseen.begin(), foreseen.begin() + 16),
              Each(Eq(0U)));
  for (size_t i = 100; i < lessons.size(); ++i) {
    EXPECT_THAT(std::bit_cast<float>(foreseen[i]),
                FloatNear(lessons[i].value, 0.2F));
  }
}

TEST(LeastSquaresTest, ForgetsWhatIsNoLongerSo) {
  std::mt19937 random(1);
  LeastSquares<ExactFloat, kInputs> squares;
  Foreseen(squares, Lessons(random, 1'000), 0.98F);
  std::vector<Lesson> lessons = Lessons(random, 1'000);
  for (Lesson &lesson : lessons) lesson.value = -lesson.value;
  std::vector<uint32_t> foreseen = Foreseen(squares, lessons, 0.98F);
  for (size_t i = 900; i < lessons.size(); ++i) {
    EXPECT_THAT(std::bit_cast<float>(foreseen[i]),
                FloatNear(lessons[i].value, 0.2F));
  }
}

// Inputs that are always equal have no one answer, and one that is always 0
// none at all.
TEST(LeastSquaresTest, EqualInputsShareTheWeight) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = Lessons(random, 1'000);
  for (Lesson &lesson : lessons) {
    lesson.inputs[2] = lesson.inputs[1];
    lesson.inputs[0] = 0;
  }
  LeastSquares<ExactFloat, kInputs> squares;
  Foreseen(squares, lessons);
  auto weight = [&](size_t input) {
    std::array<ExactFloat, kInputs> inputs = {};
    inputs[input] = ExactFloat(1.0F);
    return std::bit_cast<float>(squares.Foresee(inputs).bits());
  };
  EXPECT_THAT(weight(0), Eq(0.0F));
  EXPECT_THAT(weight(1), FloatNear(1.5F, 0.05F));
  EXPECT_THAT(weight(2), FloatNear(1.5F, 0.05F));
}

// Sums that are not finite would make weights that are no numbers.
TEST(LeastSquaresTest, KeepsTheWeightsIfTheSumsOverflow) {
  std::mt19937 random(1);
  // Each of the inputs, and the value.
  for (size_t large = 0; large <= kInputs; ++large) {
    LeastSquares<ExactFloat, kInputs> squares;
    Foreseen(squares, Lessons(random, 320));
    std::array<ExactFloat, kInputs> inputs =
        InputsOf<ExactFloat>(Lessons(random, 1)[0]);
    uint32_t before = squares.Foresee(inputs).bits();
    std::vector<Lesson> lessons = Lessons(random, 640);
    (large < kInputs ? lessons[0].inputs[large] : lessons[0].value) = 1e38F;
    Foreseen(squares, lessons);
    EXPECT_THAT(squares.Foresee(inputs).bits(), Eq(before)) << large;
  }
}

// Of all sizes, and some that are nearly the same, so that rounding matters.
std::vector<Lesson> HardLessons(std::mt19937 &random, size_t count) {
  std::vector<Lesson> lessons = Lessons(random, count);
  for (Lesson &lesson : lessons) {
    lesson.inputs[2] = lesson.inputs[1] * 1.0001F;
    lesson.inputs[3] *= 300;
    lesson.inputs[5] *= 0.001F;
    lesson.value += Number(random);
  }
  return lessons;
}

TEST(LeastSquaresTest, IntegersAloneForeseeTheSame) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = HardLessons(random, 3'000);
  LeastSquares<ExactFloat, kInputs> squares;
  LeastSquares<SoftFloat, kInputs> soft;
  EXPECT_THAT(Foreseen(soft, lessons), Eq(Foreseen(squares, lessons)));
}

// Stored data depends on these. If they differ, whoever uses it needs a new
// version of a format, and the old one stays.
TEST(LeastSquaresTest, ForeseesTheSameForGood) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = HardLessons(random, 3'000);
  LeastSquares<ExactFloat, kInputs> squares;
  uint32_t hash = 0;
  for (uint32_t bits : Foreseen(squares, lessons)) {
    hash = (hash ^ bits) * 0x9E37'79B1U;
    hash ^= hash >> 15;
  }
  EXPECT_THAT(hash, Eq(1'867'450'518U));
}

}  // namespace
}  // namespace refold
