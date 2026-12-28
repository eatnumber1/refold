// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deep_coder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/escaping.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/exact_float.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Lt;
using ::testing::SizeIs;

using Coder = DeepCoder<ExactFloat>;
constexpr uint32_t kTableBits = 16;

struct Choice {
  bool bit = false;
  uint32_t kind = 0;
  uint32_t set = 0;
  // Some have more than there may be.
  std::vector<uint32_t> contexts;
  std::vector<float> opinions;
};

template <class Float>
bool Code(DeepCoder<Float> &coder, bool bit, const Choice &choice) {
  std::vector<Float> opinions;
  for (float opinion : choice.opinions) opinions.emplace_back(opinion);
  return coder.Bit(bit, choice.kind, choice.set, choice.contexts, opinions);
}

// Some kinds and sets are beyond those that there are.
std::vector<Choice> RandomChoices(std::mt19937 &random, size_t count,
                                  size_t most_opinions = Coder::kMostOpinions +
                                                         2) {
  static constexpr auto kOdd = std::to_array<float>(
      {0, 1e30F, -1e30F, std::numeric_limits<float>::infinity(),
       std::numeric_limits<float>::quiet_NaN()});
  std::vector<Choice> choices(count);
  for (Choice &choice : choices) {
    choice.kind = static_cast<uint32_t>(random() % (Coder::kKinds + 9));
    choice.set = static_cast<uint32_t>(random() % (Coder::kSets + 9));
    choice.contexts.resize(random() % (Coder::kMostContexts + 3));
    for (uint32_t &context : choice.contexts) {
      context = static_cast<uint32_t>(random() % 50);
    }
    // It hangs on a context, but not always.
    choice.bit = random() % 20 == 0 ||
                 (choice.contexts.size() > 1 && choice.contexts[1] % 2 != 0);
    choice.opinions.resize(random() % (most_opinions + 1));
    for (float &opinion : choice.opinions) {
      opinion = random() % 9 == 0
                    ? kOdd[random() % kOdd.size()]
                    : static_cast<float>(random() % 1'000) / 100 - 5;
    }
  }
  return choices;
}

template <class Float>
std::vector<uint8_t> Written(std::span<const Choice> choices) {
  DeepCoder<Float> coder(kTableBits);
  for (const Choice &choice : choices) Code(coder, choice.bit, choice);
  return coder.Finish();
}

TEST(DeepCoderTest, ReadsWhatItWrote) {
  std::mt19937 random(1);
  for (size_t count : std::to_array<size_t>({0, 1, 2, 3, 10, 100, 50'000})) {
    std::vector<Choice> choices = RandomChoices(random, count);
    Coder writer(kTableBits);
    EXPECT_FALSE(writer.reads());
    for (const Choice &choice : choices) {
      ASSERT_THAT(Code(writer, choice.bit, choice), Eq(choice.bit));
    }
    std::vector<uint8_t> bytes = writer.Finish();
    Coder reader(bytes, kTableBits);
    EXPECT_TRUE(reader.reads());
    for (const Choice &choice : choices) {
      // It does not look at what it is given.
      ASSERT_THAT(Code(reader, !choice.bit, choice), Eq(choice.bit));
    }
  }
}

// What one kind of number wrote, the other reads, as it writes the same.
TEST(DeepCoderTest, IntegersAloneWriteTheSameBytes) {
  std::mt19937 random(2);
  std::vector<Choice> choices = RandomChoices(random, 10'000);
  // Large weights, and a memory that was asked more often than it counts.
  choices.insert(choices.end(), 5'000,
                 {.bit = true, .contexts = {1}, .opinions = {}});
  EXPECT_THAT(Written<SoftFloat>(choices), Eq(Written<ExactFloat>(choices)));
}

TEST(DeepCoderTest, WhatCanBeForeseenCostsLittle) {
  std::mt19937 random(1);
  Coder coder(kTableBits);
  constexpr size_t kBits = 100'000;
  for (size_t i = 0; i < kBits; ++i) {
    std::array<uint32_t, 2> contexts = {static_cast<uint32_t>(random() % 64),
                                        static_cast<uint32_t>(random() % 64)};
    coder.Bit(contexts[1] % 3 == 0, 1, 0, contexts);
  }
  // A twentieth of a bit each.
  EXPECT_THAT(coder.Finish(), SizeIs(Lt(kBits / 20 / 8)));
}

TEST(DeepCoderTest, WhatCannotCostsNotMuchMore) {
  std::mt19937 random(1);
  Coder coder(kTableBits);
  constexpr size_t kBits = 100'000;
  for (size_t i = 0; i < kBits; ++i) {
    std::array<uint32_t, 1> contexts = {static_cast<uint32_t>(random() % 8)};
    coder.Bit((random() & 1) != 0, 1, 0, contexts);
  }
  EXPECT_THAT(coder.Finish(), SizeIs(Lt(kBits * 102 / 100 / 8)));
}

// The opinion is right 9 times of 10, and nothing else knows anything.
TEST(DeepCoderTest, AnOpinionHelps) {
  std::mt19937 random(1);
  Coder coder(kTableBits);
  constexpr size_t kBits = 100'000;
  for (size_t i = 0; i < kBits; ++i) {
    bool bit = (random() & 1) != 0;
    bool said = random() % 10 == 0 ? !bit : bit;
    std::array<ExactFloat, 1> opinions = {ExactFloat(said ? 2.2F : -2.2F)};
    coder.Bit(bit, 1, 0, {}, opinions);
  }
  // At best 0.469 of a bit each.
  EXPECT_THAT(coder.Finish(), SizeIs(Lt(kBits * 48 / 100 / 8)));
}

TEST(DeepCoderTest, ReadsAnyBytes) {
  std::mt19937 random(1);
  for (int i = 0; i < 20; ++i) {
    std::vector<uint8_t> bytes(random() % 300);
    for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
    Coder reader(bytes, kTableBits);
    for (const Choice &choice : RandomChoices(random, 2'000)) {
      Code(reader, false, choice);
    }
  }
}

std::string End(const std::vector<uint8_t> &bytes) {
  return absl::BytesToHexString(std::string(bytes.end() - 32, bytes.end()));
}

// Stored data depends on these. If they differ, whoever uses the coder needs a
// new version of a format, and the old coder stays.
TEST(DeepCoderTest, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  // The end shows what came before.
  std::vector<uint8_t> bytes =
      Written<ExactFloat>(RandomChoices(random, 100'000));
  EXPECT_THAT(bytes, SizeIs(12'565U));
  EXPECT_THAT(
      End(bytes),
      Eq("2ee84b0fe4da34b4675641f70ddf0467377bcad9e9e6a3c2f840b9e851003f65"));
}

// It was written so when there were 4 opinions at most.
TEST(DeepCoderTest, WritesTheSameBytesForGoodOfFewOpinions) {
  std::mt19937 random(7);
  std::vector<Choice> choices =
      RandomChoices(random, 100'000, /*most_opinions=*/6);
  for (Choice &choice : choices) {
    if (choice.opinions.size() > 4) choice.opinions.resize(4);
  }
  std::vector<uint8_t> bytes = Written<ExactFloat>(choices);
  EXPECT_THAT(bytes, SizeIs(12'313U));
  EXPECT_THAT(
      End(bytes),
      Eq("e96bce0113ed07fb9be86bdbe1ec22697bd5c01b94218622d9a27ac0750e4370"));
}

// The same for what it comes to only after a long time: large weights, and a
// context that was seen more often than is counted.
TEST(DeepCoderTest, WritesTheSameBytesForGoodAfterALongTime) {
  Coder coder(kTableBits);
  std::mt19937 random(7);
  std::array<uint32_t, 1> context = {1};
  for (int i = 0; i < 1'000'000; ++i) coder.Bit(true, 0, 0, context);
  for (int i = 0; i < 3'000; ++i) {
    coder.Bit(random() % 2 == 0, 0, 0, context);
    coder.Bit(random() % 4 == 0, 1, 0, context);
  }
  std::vector<uint8_t> bytes = coder.Finish();
  EXPECT_THAT(bytes, SizeIs(822U));
  EXPECT_THAT(
      End(bytes),
      Eq("644caee40a36fd9bdde31512579973bc779204071f85818dc11af4c426158667"));
}

}  // namespace
}  // namespace refold
