// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_run.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::Le;
using ::testing::Lt;
using ::testing::SizeIs;

constexpr size_t kMiB = size_t{1} << 20;

// Words in an order that is made up, so that they pack as text does.
std::string Text(size_t size, unsigned seed = 1) {
  std::mt19937 random(seed);
  std::vector<std::string> words(500);
  for (std::string &word : words) {
    for (size_t i = random() % 8 + 2; i > 0; --i) {
      word += static_cast<char>('a' + random() % 26);
    }
  }
  std::string text;
  while (text.size() < size) {
    // The first words are used the most.
    text += words[random() % (random() % words.size() + 1)];
    text += random() % 12 == 0 ? '\n' : ' ';
  }
  text.resize(size);
  return text;
}

std::string Noise(size_t size) {
  std::mt19937 random(2);
  std::string noise(size, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

struct Split {
  std::vector<DeflateRun> runs;
  std::string unpacked;
  SplitStream whole;

  uint64_t record_bytes() const {
    uint64_t bytes = 0;
    for (const DeflateRun &run : runs) bytes += run.record.size();
    return bytes;
  }
};

absl::StatusOr<Split> SplitText(std::string_view packed) {
  Split split;
  ASSIGN_OR_RETURN(
      split.whole,
      SplitDeflate(*InMemory(packed),
                   [&](DeflateRun run, std::span<const uint8_t> unpacked) {
                     EXPECT_EQ(run.unpacked_size, unpacked.size());
                     split.unpacked.append(unpacked.begin(), unpacked.end());
                     split.runs.push_back(std::move(run));
                     return absl::OkStatus();
                   }));
  return split;
}

// Makes the runs again, the last one first: none needs another.
absl::StatusOr<std::string> Rebuild(const Split &split) {
  std::string packed;
  size_t end = split.unpacked.size();
  for (auto run = split.runs.rbegin(); run != split.runs.rend(); ++run) {
    size_t begin = end - run->unpacked_size;
    size_t window = std::min(begin, kDeflateWindow);
    std::vector<uint8_t> unpacked(
        split.unpacked.begin() + static_cast<ptrdiff_t>(begin - window),
        split.unpacked.begin() + static_cast<ptrdiff_t>(end));
    ASSIGN_OR_RETURN(std::vector<uint8_t> made,
                     RebuildRun(unpacked, window, run->record));
    EXPECT_EQ(made.size(), run->packed_size);
    packed.insert(packed.begin(), made.begin(), made.end());
    end = begin;
  }
  return packed;
}

// That the runs make `packed` up to where they end, and returns them.
absl::StatusOr<Split> CheckedSplit(std::string_view packed) {
  ASSIGN_OR_RETURN(Split split, SplitText(packed));
  ASSIGN_OR_RETURN(std::string made, Rebuild(split));
  EXPECT_EQ(split.whole.packed_size, made.size());
  EXPECT_EQ(split.whole.unpacked_size, split.unpacked.size());
  EXPECT_TRUE(packed.starts_with(made));
  return split;
}

// zlib is what most zips are packed with, and gives streams of any settings.
// recompress_zip_test has the zips of whole programs.
TEST(DeflateRunTest, WhatZlibPackedNeedsNextToNoRecord) {
  std::string text = Text(5 * kMiB);
  for (int level : {1, 4, 6, 9}) {
    for (int memory : {8, 9}) {
      SCOPED_TRACE(testing::Message() << level << ' ' << memory);
      std::string packed = ZlibDeflate(text, level, memory);
      ASSERT_OK_AND_ASSIGN(Split split, CheckedSplit(packed));
      EXPECT_THAT(split.whole.rest, IsOk());
      EXPECT_EQ(split.whole.packed_size, packed.size());
      EXPECT_TRUE(split.unpacked == text);
      EXPECT_THAT(split.record_bytes(), Lt(packed.size() / 100));
    }
  }
}

TEST(DeflateRunTest, ARunIsShortHoweverLongTheStreamIs) {
  ASSERT_OK_AND_ASSIGN(Split split,
                       CheckedSplit(ZlibDeflate(Text(9 * kMiB), 6)));
  EXPECT_THAT(split.runs, SizeIs(testing::Ge(8U)));
  EXPECT_THAT(split.runs,
              Each(testing::Field(&DeflateRun::unpacked_size, Le(2 * kMiB))));
}

absl::StatusOr<uint64_t> SearchedFor(std::string_view contents) {
  constexpr int kLevel = 9;
  ASSIGN_OR_RETURN(Split split, CheckedSplit(ZlibDeflate(contents, kLevel)));
  uint64_t searched = 0;
  for (const DeflateRun &run : split.runs) searched += run.searched;
  return searched;
}

// Of the same size, and with nothing to find, matches as in text, or a pattern
// that a byte ends now and then, so that all places before it are tried.
// No proof: preflate, which counts, is code of others.
TEST(DeflateRunTest, ARunSaysHowMuchIsSearched) {
  constexpr size_t kBetween = 401;
  constexpr size_t kMuch = 50 * kMiB;
  constexpr size_t kSize = kMiB / 4;
  std::string noise = Noise(kSize);
  std::string pattern(kSize, 'a');
  for (size_t i = 0; i < pattern.size(); i += 2) pattern[i] = 'b';
  for (size_t i = 0; i < pattern.size(); i += kBetween) pattern[i] = noise[i];
  EXPECT_THAT(SearchedFor(noise), IsOkAndHolds(Lt(kMiB)));
  EXPECT_THAT(SearchedFor(Text(kSize)), IsOkAndHolds(testing::Gt(kMiB)));
  EXPECT_THAT(SearchedFor(pattern), IsOkAndHolds(testing::Gt(kMuch)));
}

TEST(DeflateRunTest, BlocksOfEveryKindComeBack) {
  constexpr int kHuffmanOnly = 2;
  constexpr int kFixed = 4;
  for (const std::string &packed :
       {ZlibDeflate("", 6), ZlibDeflate("a", 9), ZlibDeflate("", 0),
        ZlibDeflate(Text(3 * kMiB), 0), ZlibDeflate(Text(3 * kMiB), 6, 1),
        ZlibDeflate(Text(3 * kMiB), 6, 8, kFixed),
        ZlibDeflate(Text(3 * kMiB), 6, 8, kHuffmanOnly),
        ZlibDeflate(Noise(3 * kMiB), 6),
        ZlibDeflate(std::string(20 * kMiB, '\0'), 9),
        ZlibDeflate(Noise(kMiB) + Text(kMiB) + Noise(kMiB), 6)}) {
    ASSERT_OK_AND_ASSIGN(Split split, CheckedSplit(packed));
    EXPECT_THAT(split.whole.rest, IsOk());
    EXPECT_EQ(split.whole.packed_size, packed.size());
  }
}

TEST(DeflateRunTest, WhatFollowsTheStreamIsNotOfIt) {
  std::string packed = ZlibDeflate(Text(1000), 6);
  ASSERT_OK_AND_ASSIGN(Split split, CheckedSplit(packed + "and more"));
  EXPECT_THAT(split.whole.rest, IsOk());
  EXPECT_EQ(split.whole.packed_size, packed.size());
}

// The bits after the end of the stream may be anything.
TEST(DeflateRunTest, TheLastBitsComeBack) {
  std::string packed = ZlibDeflate("some text, some text", 6);
  for (unsigned bits = 1; bits < 8; ++bits) {
    std::string other = packed;
    // The end of a block of the fixed code is seven zeros.
    other.back() = static_cast<char>(other.back() | 1 << bits);
    absl::StatusOr<Split> split = CheckedSplit(other);
    EXPECT_THAT(split, IsOk());
  }
}

TEST(DeflateRunTest, TheBlocksBeforeDamageAreTaken) {
  std::string packed = ZlibDeflate(Text(6 * kMiB), 6);
  ASSERT_OK_AND_ASSIGN(Split cut, CheckedSplit(std::string_view(packed).substr(
                                      0, packed.size() / 2)));
  EXPECT_THAT(cut.whole.rest, StatusIs(absl::StatusCode::kDataLoss));
  // A block has 16,383 symbols, which are far less than 100 KiB of it.
  EXPECT_THAT(cut.whole.packed_size,
              testing::Ge(packed.size() / 2 - 100 * 1024));

  // A header of a block of a kind that there is not.
  std::string bad =
      packed.substr(0, cut.whole.packed_size) + std::string(1000, '\xff');
  ASSERT_OK_AND_ASSIGN(Split split, CheckedSplit(bad));
  EXPECT_THAT(split.whole.rest, StatusIs(absl::StatusCode::kDataLoss));
}

TEST(DeflateRunTest, NoDamageIsTooMuch) {
  std::string text = Text(60000) + Noise(3000) + std::string(3000, 'x');
  std::mt19937 random(3);
  for (int level : {0, 1, 6, 9}) {
    std::string packed = ZlibDeflate(text, level);
    for (int i = 0; i < 100; ++i) {
      std::string bad = packed;
      for (size_t flips = random() % 3 + 1; flips > 0; --flips) {
        char &byte = bad[random() % (i % 2 == 0 ? bad.size() : 200)];
        byte = static_cast<char>(byte ^ 1 << random() % 8);
      }
      EXPECT_THAT(CheckedSplit(bad), IsOk());
    }
  }
}

// What preflate takes that zlib does not, or the other way around, shows best
// in the shortest streams, and of those all can be tried.
TEST(DeflateRunTest, EveryShortStreamComesBack) {
  size_t whole = 0;
  std::string packed(3, '\0');
  for (uint32_t i = 0; i < uint32_t{1} << 16; ++i) {
    packed[0] = static_cast<char>(i & 0xFF);
    packed[1] = static_cast<char>(i >> 8);
    // The end of a block of the fixed code is zeros.
    ASSERT_OK_AND_ASSIGN(Split split, CheckedSplit(packed));
    if (split.whole.rest.ok()) ++whole;
  }
  EXPECT_GT(whole, 300);
}

TEST(DeflateRunTest, AFailedReadIsAnError) {
  std::string packed = ZlibDeflate(Text(2 * kMiB), 6);
  size_t bad = packed.size() - 1;
  EXPECT_THAT(SplitDeflate(MemoryBytes(packed, bad),
                           [](const DeflateRun &, std::span<const uint8_t>) {
                             return absl::OkStatus();
                           }),
              testing::Not(IsOk()));
}

}  // namespace
}  // namespace refold
