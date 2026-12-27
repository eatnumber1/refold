// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mixing_coder_1.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/escaping.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold::version_1 {
namespace {

using ::testing::Lt;
using ::testing::SizeIs;

struct Choice {
  enum class Method { kBit, kPlainBit, kBits } method = Method::kBit;
  uint32_t value = 0;
  // Of a bit: how many of `contexts` it has. Of bits: how many they are.
  uint32_t count = 0;
  uint32_t kind = 0;
  uint32_t set = 0;
  // More than there may be.
  std::array<uint32_t, MixingCoder::kMostContexts + 2> contexts = {};
};

uint32_t Code(MixingCoder &coder, uint32_t value, const Choice &choice) {
  switch (choice.method) {
    case Choice::Method::kBit:
      return coder.Bit(value != 0, choice.kind, choice.set,
                       std::span(choice.contexts).first(choice.count))
                 ? 1
                 : 0;
    case Choice::Method::kPlainBit:
      return coder.PlainBit(value != 0) ? 1 : 0;
    case Choice::Method::kBits:
      return coder.Bits(value, choice.count);
  }
}

std::vector<Choice> RandomChoices(std::mt19937 &random, size_t count) {
  std::vector<Choice> choices(count);
  for (Choice &choice : choices) {
    // Some are beyond those that there are.
    choice.kind = static_cast<uint32_t>(random() % (MixingCoder::kKinds + 9));
    choice.set = static_cast<uint32_t>(random() % (MixingCoder::kSets + 9));
    for (uint32_t &context : choice.contexts) {
      context = static_cast<uint32_t>(random() % 50);
    }
    switch (random() % 8) {
      case 0:
        choice.method = Choice::Method::kPlainBit;
        choice.value = static_cast<uint32_t>(random() % 2);
        break;
      case 1:
        choice.method = Choice::Method::kBits;
        choice.count = static_cast<uint32_t>(random() % 33);
        choice.value = static_cast<uint32_t>(
            random() & ((uint64_t{1} << choice.count) - 1));
        break;
      default:
        choice.count =
            static_cast<uint32_t>(random() % (choice.contexts.size() + 1));
        // It hangs on a context, but not always.
        choice.value = random() % 20 == 0 ? 1 : choice.contexts[1] % 2;
        break;
    }
  }
  return choices;
}

TEST(MixingCoder1Test, ReadsWhatItWrote) {
  std::mt19937 random(1);
  for (size_t count : std::to_array<size_t>({0, 1, 2, 3, 10, 100, 50'000})) {
    std::vector<Choice> choices = RandomChoices(random, count);
    MixingCoder writer;
    EXPECT_FALSE(writer.reads());
    for (const Choice &choice : choices) {
      ASSERT_EQ(Code(writer, choice.value, choice), choice.value);
    }
    std::vector<uint8_t> bytes = writer.Finish();
    MixingCoder reader(bytes);
    EXPECT_TRUE(reader.reads());
    for (const Choice &choice : choices) {
      // It does not look at what it is given.
      ASSERT_EQ(Code(reader, ~choice.value, choice), choice.value);
    }
  }
}

TEST(MixingCoder1Test, ReadsWhatNeverChangesAndThenDoes) {
  constexpr int kBits = 60'000;
  std::array<uint32_t, MixingCoder::kMostContexts> contexts = {};
  auto bit_at = [](int i) { return i < kBits / 2 || i % 2 == 0; };
  MixingCoder writer;
  for (int i = 0; i < kBits; ++i) writer.Bit(bit_at(i), 1, 0, contexts);
  std::vector<uint8_t> bytes = writer.Finish();
  MixingCoder reader(bytes);
  for (int i = 0; i < kBits; ++i) {
    ASSERT_EQ(reader.Bit(false, 1, 0, contexts), bit_at(i)) << i;
  }
}

TEST(MixingCoder1Test, WhatCanBeForeseenCostsLittle) {
  std::mt19937 random(1);
  MixingCoder coder;
  constexpr int kBits = 100'000;
  for (int i = 0; i < kBits; ++i) {
    std::array<uint32_t, 2> contexts = {static_cast<uint32_t>(random() % 64),
                                        static_cast<uint32_t>(random() % 64)};
    coder.Bit(contexts[1] % 3 == 0, 1, 0, contexts);
  }
  // A twentieth of a bit each.
  EXPECT_THAT(coder.Finish(), SizeIs(Lt(size_t{kBits} / 20 / 8)));
}

TEST(MixingCoder1Test, WhatCannotCostsNotMuchMore) {
  std::mt19937 random(1);
  MixingCoder coder;
  constexpr int kBits = 100'000;
  for (int i = 0; i < kBits; ++i) {
    std::array<uint32_t, 1> contexts = {static_cast<uint32_t>(random() % 8)};
    coder.Bit((random() & 1) != 0, 1, 0, contexts);
  }
  EXPECT_THAT(coder.Finish(), SizeIs(Lt(size_t{kBits} * 102 / 100 / 8)));
}

TEST(MixingCoder1Test, ReadsAnyBytes) {
  std::mt19937 random(1);
  for (int i = 0; i < 20; ++i) {
    std::vector<uint8_t> bytes(random() % 300);
    for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
    MixingCoder reader(bytes);
    for (const Choice &choice : RandomChoices(random, 2'000)) {
      uint32_t value = Code(reader, 0, choice);
      if (choice.method == Choice::Method::kBits && choice.count < 32) {
        ASSERT_LT(value, 1U << choice.count);
      }
    }
  }
}

// Stored data depends on these. If they differ, whoever uses the coder needs a
// new version of a format, and the old coder stays.
TEST(MixingCoder1Test, WritesTheSameBytesForGood) {
  MixingCoder coder;
  std::mt19937 random(7);
  // The end shows what came before.
  for (const Choice &choice : RandomChoices(random, 200'000)) {
    Code(coder, choice.value, choice);
  }
  std::vector<uint8_t> bytes = coder.Finish();
  EXPECT_THAT(bytes, SizeIs(62'997U));
  bytes.erase(bytes.begin(), bytes.end() - 32);
  EXPECT_EQ(absl::BytesToHexString(std::string(bytes.begin(), bytes.end())),
            "62d3e769cc913c9fad003e26bb82430b7582ffa0c9afd3606e3fe04679494b7c");
}

// The same for the limits that it comes to only after a long time: those of the
// weights and of how often a context was seen.
TEST(MixingCoder1Test, WritesTheSameBytesForGoodAfterALongTime) {
  MixingCoder coder;
  std::mt19937 random(7);
  std::array<uint32_t, 1> context = {1};
  for (int i = 0; i < 3'000'000; ++i) coder.Bit(true, 0, 0, {});
  for (int i = 0; i < 3'000; ++i) {
    coder.Bit(random() % 2 == 0, 0, 0, {});
    coder.Bit(random() % 4 == 0, 1, 0, context);
  }
  std::vector<uint8_t> bytes = coder.Finish();
  EXPECT_THAT(bytes, SizeIs(5'839U));
  bytes.erase(bytes.begin(), bytes.end() - 32);
  EXPECT_EQ(absl::BytesToHexString(std::string(bytes.begin(), bytes.end())),
            "595174000a3eb0c207e2d86f5b52b02bb0dc661d6b4e5af6c5a651693a7890e6");
}

}  // namespace
}  // namespace refold::version_1
