// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/choice_coder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/escaping.h"
#include "gtest/gtest.h"
#include "refold/coder_range.h"

namespace refold {
namespace {

constexpr uint32_t kTableBits = 12;

// One choice of each kind that there is.
struct Choice {
  enum class Kind { kBit, kBits, kNumber } kind = Kind::kBit;
  uint32_t value = 0;
  // Of a bit: how many of `contexts` it has. Of bits: how many they are.
  uint32_t count = 0;
  std::array<uint32_t, ChoiceCoder::kMostContexts> contexts = {};
};

uint32_t Code(ChoiceCoder &coder, uint32_t value, const Choice &choice) {
  switch (choice.kind) {
    case Choice::Kind::kBit:
      return coder.Bit(value != 0, choice.contexts[0] % ChoiceCoder::kKinds,
                       std::span(choice.contexts).first(choice.count))
                 ? 1
                 : 0;
    case Choice::Kind::kBits:
      return coder.Bits(value, choice.count);
    case Choice::Kind::kNumber:
      return coder.Number(value, choice.contexts[0] % 8, choice.contexts[1]);
  }
}

std::vector<Choice> RandomChoices(std::mt19937 &random, size_t count) {
  std::vector<Choice> choices(count);
  for (Choice &choice : choices) {
    choice.kind = static_cast<Choice::Kind>(random() % 3);
    for (uint32_t &context : choice.contexts) {
      context = static_cast<uint32_t>(random() % 50);
    }
    auto value = static_cast<uint32_t>(random() >> (random() % 32));
    switch (choice.kind) {
      case Choice::Kind::kBit:
        choice.count = static_cast<uint32_t>(random() % 7);
        // It hangs on a context, but not always.
        choice.value = random() % 20 == 0 ? 1 : choice.contexts[1] % 2;
        break;
      case Choice::Kind::kBits:
        choice.count = static_cast<uint32_t>(random() % 33);
        choice.value =
            static_cast<uint32_t>(value & ((uint64_t{1} << choice.count) - 1));
        break;
      case Choice::Kind::kNumber:
        choice.value =
            random() % 9 == 0 ? std::numeric_limits<uint32_t>::max() : value;
        break;
    }
  }
  return choices;
}

TEST(ChoiceCoderTest, ReadsWhatItWrote) {
  std::mt19937 random(1);
  for (size_t count : std::to_array<size_t>({0, 1, 2, 3, 10, 100, 10'000})) {
    std::vector<Choice> choices = RandomChoices(random, count);
    ChoiceCoder writer(kTableBits);
    EXPECT_FALSE(writer.reads());
    for (const Choice &choice : choices) {
      EXPECT_EQ(Code(writer, choice.value, choice), choice.value);
    }
    std::vector<uint8_t> bytes = writer.Finish();
    ChoiceCoder reader(kTableBits, bytes);
    EXPECT_TRUE(reader.reads());
    for (const Choice &choice : choices) {
      ASSERT_EQ(Code(reader, 0, choice), choice.value);
    }
  }
}

TEST(ChoiceCoderTest, WhatCanBeForeseenCostsLittle) {
  std::mt19937 random(1);
  ChoiceCoder coder(kTableBits);
  constexpr int kBits = 100'000;
  for (int i = 0; i < kBits; ++i) {
    std::array<uint32_t, 2> contexts = {static_cast<uint32_t>(random() % 64),
                                        static_cast<uint32_t>(random() % 64)};
    coder.Bit(contexts[0] % 3 == 0, 1, contexts);
  }
  // A twentieth of a bit each.
  EXPECT_LT(coder.Finish().size(), kBits / 20 / 8);
}

TEST(ChoiceCoderTest, WhatCannotCostsNoMuchMore) {
  std::mt19937 random(1);
  ChoiceCoder coder(kTableBits);
  constexpr int kBits = 100'000;
  for (int i = 0; i < kBits; ++i) {
    std::array<uint32_t, 1> contexts = {static_cast<uint32_t>(random() % 8)};
    coder.Bit((random() & 1) != 0, 1, contexts);
  }
  EXPECT_LT(coder.Finish().size(), kBits * 102 / 100 / 8);
}

TEST(ChoiceCoderTest, ReadsAnyBytes) {
  std::mt19937 random(1);
  for (int i = 0; i < 100; ++i) {
    std::vector<uint8_t> bytes(random() % 300);
    for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
    ChoiceCoder reader(kTableBits, bytes);
    for (const Choice &choice : RandomChoices(random, 1'000)) {
      uint32_t value = Code(reader, 0, choice);
      if (choice.kind == Choice::Kind::kBits && choice.count < 32) {
        ASSERT_LT(value, 1U << choice.count);
      }
    }
  }
}

// Stored data depends on these. If they differ, whoever uses the coder needs a
// new version of a format, and the old coder stays.
TEST(ChoiceCoderTest, WritesTheSameBytesForGood) {
  ChoiceCoder coder(kTableBits);
  std::mt19937 random(7);
  for (const Choice &choice : RandomChoices(random, 24)) {
    Code(coder, choice.value, choice);
  }
  std::vector<uint8_t> bytes = coder.Finish();
  EXPECT_EQ(absl::BytesToHexString(std::string(bytes.begin(), bytes.end())),
            "334b9ffffe680000171a91ce1612541a001043d5ee3dbd6947f0021ac5dbffff"
            "c96bb1a1c04d9153b50d1fc9809f20efe5e09694202aecb98c923b36633de270"
            "2f68d2c1a9");
}

TEST(CoderRangeTest, EndsWithAByteThatIsLeft) {
  for (CoderRange range :
       {CoderRange{.low = 0, .high = 0x0100'0000},
        CoderRange{.low = 1, .high = 0x0100'0000},
        CoderRange{.low = 0x7FFF'FFFF, .high = 0x8000'0000},
        CoderRange{.low = 0xFEFF'FFFF, .high = 0xFFFF'FFFF}}) {
    ASSERT_FALSE(range.HasByte());
    uint32_t number = uint32_t{range.LastByte()} << 24;
    EXPECT_LE(range.low, number);
    EXPECT_LE(number, range.high);
  }
}

}  // namespace
}  // namespace refold
