// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/small_network.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <span>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/exact_float.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;

constexpr size_t kPlaces = 3;
constexpr size_t kQuestions = 2;

struct Lesson {
  std::vector<float> inputs;
  size_t place = 0;
  size_t question = 0;
  bool bit = false;
};

template <class Float>
float Foresee(SmallNetwork<Float> &network, const Lesson &lesson) {
  std::vector<Float> inputs;
  for (float input : lesson.inputs) inputs.emplace_back(input);
  return std::bit_cast<float>(
      network.Foresee(inputs, lesson.place, lesson.question).bits());
}

// What it says of each before it learns it.
template <class Float>
std::vector<float> Foreseen(SmallNetwork<Float> &network,
                            std::span<const Lesson> lessons) {
  std::vector<float> foreseen;
  for (const Lesson &lesson : lessons) {
    foreseen.push_back(Foresee(network, lesson));
    network.Learn(lesson.bit);
  }
  return foreseen;
}

// Whether two inputs have the same sign, which no sum of them says. One
// question is the opposite of the other, and at one place it is always 1.
std::vector<Lesson> Lessons(std::mt19937 &random, size_t count) {
  std::vector<Lesson> lessons(count);
  for (Lesson &lesson : lessons) {
    for (int i = 0; i < 5; ++i) {
      lesson.inputs.push_back(static_cast<float>(random() % 201) / 100 - 1);
    }
    lesson.place = random() % kPlaces;
    lesson.question = random() % kQuestions;
    lesson.bit = (lesson.inputs[1] < 0) == (lesson.inputs[3] < 0);
    if (lesson.question == 1) lesson.bit = !lesson.bit;
    if (lesson.place == 2) lesson.bit = true;
  }
  return lessons;
}

// In bits, for each.
double CostOf(std::span<const float> foreseen,
              std::span<const Lesson> lessons) {
  double cost = 0;
  for (size_t i = 0; i < foreseen.size(); ++i) {
    double logit = static_cast<double>(foreseen[i]);
    cost += std::log2(1 + std::exp(lessons[i].bit ? -logit : logit));
  }
  return cost / static_cast<double>(foreseen.size());
}

TEST(SmallNetworkTest, LearnsWhatNoSumSays) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = Lessons(random, 40'000);
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  std::vector<float> foreseen = Foreseen(network, lessons);
  // It knows nothing at first, and most in the end.
  EXPECT_THAT(
      CostOf(std::span(foreseen).first(100), std::span(lessons).first(100)),
      Gt(0.8));
  EXPECT_THAT(
      CostOf(std::span(foreseen).last(5'000), std::span(lessons).last(5'000)),
      Lt(0.2));
}

// Also inputs that no caller should have, and more of them than there may be.
std::vector<Lesson> HardLessons(std::mt19937 &random, size_t count) {
  std::vector<Lesson> lessons = Lessons(random, count);
  for (Lesson &lesson : lessons) {
    lesson.inputs.resize(random() % 70);
    for (float &input : lesson.inputs) {
      if (random() % 1'000 == 0) input = random() % 2 == 0 ? 1'000 : -1'000;
      if (random() % 4 == 0) input = -0.0F;
    }
  }
  return lessons;
}

TEST(SmallNetworkTest, IntegersAloneForeseeTheSame) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = HardLessons(random, 2'000);
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  SmallNetwork<SoftFloat> soft(kPlaces, kQuestions);
  EXPECT_THAT(Foreseen(soft, lessons), Eq(Foreseen(network, lessons)));
}

// It may not go wild, whatever it is told.
TEST(SmallNetworkTest, SaysNothingBeyondItsLimits) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = HardLessons(random, 20'000);
  // What is so easy to foresee gets to both of them.
  for (Lesson &lesson : lessons) {
    lesson.inputs.assign(9, lesson.bit ? 3.0F : -3.0F);
  }
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  std::vector<float> foreseen = Foreseen(network, lessons);
  EXPECT_THAT(std::ranges::min(foreseen), Eq(-9.0F));
  EXPECT_THAT(std::ranges::max(foreseen), Eq(9.0F));
}

// One number that is none, or is far too large, may not spoil all that comes
// after it.
TEST(SmallNetworkTest, LearnsInSpiteOfBadInputs) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = Lessons(random, 40'000);
  std::vector<Lesson> bad = lessons;
  for (size_t i = 0; i < 3; ++i) {
    bad[i * 1'000].inputs.assign(
        64, std::array{std::numeric_limits<float>::infinity(),
                       std::numeric_limits<float>::quiet_NaN(), 1e30F}[i]);
  }
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  std::vector<float> foreseen = Foreseen(network, bad);
  EXPECT_THAT(
      CostOf(std::span(foreseen).last(5'000), std::span(lessons).last(5'000)),
      Lt(0.25));
}

// To learn may be left out, and then nothing changes.
TEST(SmallNetworkTest, ForeseeingAloneChangesNothing) {
  std::mt19937 random(1);
  std::vector<Lesson> lessons = Lessons(random, 200);
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  SmallNetwork<ExactFloat> asked(kPlaces, kQuestions);
  for (const Lesson &lesson : lessons) {
    Foresee(asked, lessons[0]);
    EXPECT_THAT(Foresee(asked, lesson), Eq(Foresee(network, lesson)));
    asked.Learn(lesson.bit);
    network.Learn(lesson.bit);
  }
}

// Stored data depends on these. If they differ, whoever uses it needs a new
// version of a format, and the old one stays.
TEST(SmallNetworkTest, ForeseesTheSameForGood) {
  std::mt19937 random(1);
  SmallNetwork<ExactFloat> network(kPlaces, kQuestions);
  uint32_t hash = 0;
  for (float logit : Foreseen(network, HardLessons(random, 20'000))) {
    hash = (hash ^ std::bit_cast<uint32_t>(logit)) * 0x9E37'79B1U;
    hash ^= hash >> 15;
  }
  EXPECT_THAT(hash, Eq(3'071'074'375U));
}

}  // namespace
}  // namespace refold
