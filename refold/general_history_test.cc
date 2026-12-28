// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_history.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/general_pack.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Ne;

GeneralHistory After(std::string_view text) {
  GeneralHistory history(text.size());
  for (char byte : text) history.Add(static_cast<uint8_t>(byte));
  return history;
}

TEST(GeneralHistoryTest, WhatIsBeforeTheBeginningIsZero) {
  GeneralHistory history(3);
  for (const GeneralContext &context : GeneralContexts()) {
    history.HashOf(context);
  }
  EXPECT_EQ(history.Back(1), 0);
  history.Add(7);
  EXPECT_EQ(history.Back(0), 0);
  EXPECT_EQ(history.Back(1), 7);
  EXPECT_EQ(history.Back(2), 0);
}

// A context that is there twice would cost time and say nothing new.
TEST(GeneralHistoryTest, NoTwoContextsAreTheSame) {
  std::mt19937 random(1);
  GeneralHistory history(5'000);
  // What each context was at the end and at some places before it.
  std::vector<std::vector<uint64_t>> hashes(GeneralContexts().size());
  for (int i = 0; i < 5'000; ++i) {
    history.Add(static_cast<uint8_t>("ab 1\n\0A,"[random() % 8]));
    if (i % 501 != 0) continue;
    for (size_t j = 0; j < hashes.size(); ++j) {
      hashes[j].push_back(history.HashOf(GeneralContexts()[j]));
    }
  }
  std::map<std::vector<uint64_t>, size_t> seen;
  for (size_t j = 0; j < hashes.size(); ++j) {
    auto [other, is_new] = seen.emplace(hashes[j], j);
    EXPECT_TRUE(is_new) << j << " is " << other->second;
  }
}

TEST(GeneralHistoryTest, OnlyWhatAContextHasCounts) {
  auto alike = [](const GeneralContext &context, std::string_view one,
                  std::string_view other) {
    return After(one).HashOf(context) == After(other).HashOf(context);
  };
  EXPECT_TRUE(alike({.last = 2}, "abc", "xbc"));
  EXPECT_FALSE(alike({.last = 3}, "abc", "xbc"));
  EXPECT_TRUE(alike({.before = 0xFF00}, "abc", "xbz"));
  EXPECT_FALSE(alike({.before = 0xFF00}, "abc", "ayc"));
  EXPECT_TRUE(alike({.modulo = 4}, "a", "bcdef"));
  EXPECT_FALSE(alike({.modulo = 4}, "a", "bcde"));
  // Small and capital letters are the same in a word.
  EXPECT_TRUE(alike({.words = 1}, "one Two", "three two"));
  EXPECT_FALSE(alike({.words = 3}, "one Two", "three two"));
  // The group of four that has begun, and what of those before is asked for.
  EXPECT_TRUE(alike({.fours = true}, "abcdef", "wxyzef"));
  EXPECT_FALSE(
      alike({.fours = true, .fours_before = 0xFF}, "abcdef", "wxyzef"));
  EXPECT_TRUE(alike({.fours = true, .fours_before = 0xFF}, "abcdef", "wxydef"));
  using Text = GeneralContext::Text;
  EXPECT_TRUE(alike({.text = Text::kShapeOfFour}, "ab12", "xy98"));
  EXPECT_FALSE(alike({.text = Text::kShapeOfFour}, "ab12", "xy9z"));
  EXPECT_TRUE(alike({.text = Text::kAboveAndLast}, "abcd\nxyz", ".d\nz"));
  using Seen = GeneralContext::After;
  EXPECT_TRUE(alike({.after = Seen::kOneTwo}, "abxab.a", "ab, ab-a"));
  EXPECT_FALSE(alike({.after = Seen::kOneTwo}, "abxab.a", "abxac.a"));
}

TEST(GeneralHistoryTest, ItFindsHowLongRecordsAre) {
  std::mt19937 random(1);
  for (size_t record : {8U, 28U, 100U, 1'500U}) {
    SCOPED_TRACE(record);
    // A few bytes of each never change.
    GeneralHistory history(20'000);
    for (size_t i = 0; i < 20'000; ++i) {
      size_t at = i % record;
      history.Add(static_cast<uint8_t>(at % 4 == 0 ? at * 37 % 251 + 1
                                                   : random() & 0xFF));
    }
    if (record <= 32) {
      EXPECT_THAT(history.short_record(), Eq(record));
    } else {
      // Two or more of them together are as good.
      EXPECT_THAT(history.long_record() % record, Eq(0U));
    }
  }
}

TEST(GeneralHistoryTest, ItKnowsTheLineAbove) {
  GeneralHistory history = After("ab\ncdef\ngh");
  EXPECT_EQ(history.line_column(), 2U);
  EXPECT_EQ(history.above_in_line(), 'e');
  history.Add('i');
  history.Add('j');
  // The line above has ended.
  EXPECT_EQ(history.above_in_line(), '\n');
  history.Add('k');
  EXPECT_EQ(history.above_in_line(), 0);
}

}  // namespace
}  // namespace refold
