// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The numbers and their distances are proven to come back, and so is that what
// is taken does not overlap (refold/core/proof). What is left is that writer
// and reader have the same parts in the same order. The writer makes a
// std::string that grows, whose code crux-llvm does not have, so that part is a
// test.
#include "refold/rar3_chunk_head.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/encoding.h"
#include "refold/rar3_filters.h"
#include "refold/rar3_format.h"
#include "refold/rar3_raw.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

// The last group ends where the contents do.
constexpr Rar3ChunkPlace kChunk = {
    .index = 7, .offset = 5000, .size = 1000, .contents_size = 6090};

// A head whose lists reach over both ends of the window and the chunk.
Rar3ChunkHead FullHead() {
  auto use = [](uint64_t begin, uint64_t length) {
    return Rar3FilterUse{.kind = Rar3FilterKind::kRgb,
                         .begin = begin,
                         .length = length,
                         .registers = {30, 2}};
  };
  Rar3FilterUse second = use(3900, 200);
  second.kind = Rar3FilterKind::kE8;
  return {.window = 1000,
          .back = 3,
          .calls = {{1, 2, 3}, {}, {4}},
          .groups = {{.begin = 3900,
                      .length = 200,
                      .offset = 77,
                      .uses = {use(3900, 200), second}},
                     {.begin = 5990,
                      .length = 100,
                      .offset = 5,
                      .uses = {use(5990, 100)}}},
          .patches = {{.begin = 3999, .bytes = {9, 9}},
                      {.begin = 4001, .bytes = {8}}}};
}

absl::StatusOr<Rar3ChunkHead> Take(const std::string &text) {
  Decoder decoder = {.left = text};
  absl::StatusOr<Rar3ChunkHead> head = TakeRar3ChunkHead(decoder, kChunk);
  if (head.ok()) {
    EXPECT_EQ(decoder.left, "rest");
  }
  return head;
}

std::string TextOf(const Rar3ChunkHead &head) {
  std::string text;
  AppendRar3ChunkHead(text, head, kChunk.offset);
  return text + "rest";
}

TEST(Rar3ChunkHeadTest, ComesBack) {
  Rar3ChunkHead head = FullHead();
  ASSERT_OK_AND_ASSIGN(Rar3ChunkHead back, Take(TextOf(head)));
  EXPECT_EQ(back.window, head.window);
  EXPECT_EQ(back.back, head.back);
  EXPECT_EQ(back.calls, head.calls);
  ASSERT_EQ(back.groups.size(), head.groups.size());
  for (size_t i = 0; i < head.groups.size(); ++i) {
    const Rar3FilterGroup &one = back.groups[i];
    const Rar3FilterGroup &other = head.groups[i];
    EXPECT_EQ(one.begin, other.begin);
    EXPECT_EQ(one.length, other.length);
    EXPECT_EQ(one.offset, other.offset);
    ASSERT_EQ(one.uses.size(), other.uses.size());
    for (size_t j = 0; j < one.uses.size(); ++j) {
      EXPECT_EQ(one.uses[j].kind, other.uses[j].kind);
      EXPECT_EQ(one.uses[j].begin, other.uses[j].begin);
      EXPECT_EQ(one.uses[j].length, other.uses[j].length);
      EXPECT_EQ(one.uses[j].registers, other.uses[j].registers);
    }
  }
  ASSERT_EQ(back.patches.size(), head.patches.size());
  for (size_t i = 0; i < head.patches.size(); ++i) {
    EXPECT_EQ(back.patches[i].begin, head.patches[i].begin);
    EXPECT_EQ(back.patches[i].bytes, head.patches[i].bytes);
  }
}

TEST(Rar3ChunkHeadTest, WhatNoWriterMakesIsDamage) {
  const std::vector<std::function<void(Rar3ChunkHead &)>> changes = {
      [](Rar3ChunkHead &head) { head.window = kChunk.offset + 1; },
      [](Rar3ChunkHead &head) { head.back = kChunk.index + 1; },
      [](Rar3ChunkHead &head) { head.groups[0].uses.clear(); },
      [](Rar3ChunkHead &head) {
        head.groups[0].uses.resize(kRar3MostFiltersTogether + 1);
      },
      [](Rar3ChunkHead &head) {
        head.groups[0].uses[0].kind = static_cast<Rar3FilterKind>(6);
      },
      // Lines too short for an image, and more than a filter has room for.
      [](Rar3ChunkHead &head) { head.groups[0].uses[0].registers = {2}; },
      [](Rar3ChunkHead &head) { head.groups[1].length = 1 << 20; },
      [](Rar3ChunkHead &head) { head.groups[1].begin = 4099; },
      [](Rar3ChunkHead &head) { head.groups[1].length = 101; },
      [](Rar3ChunkHead &head) { head.patches[1].begin = 4000; },
      [](Rar3ChunkHead &head) { head.patches[1].bytes.clear(); },
  };
  for (size_t i = 0; i < changes.size(); ++i) {
    Rar3ChunkHead head = FullHead();
    changes[i](head);
    EXPECT_THAT(Take(TextOf(head)), StatusIs(absl::StatusCode::kDataLoss)) << i;
  }
  std::string text = TextOf(FullHead());
  text.resize(text.size() - 4);
  for (size_t size = 0; size < text.size(); ++size) {
    EXPECT_THAT(Take(text.substr(0, size)),
                StatusIs(absl::StatusCode::kDataLoss))
        << size;
  }
}

TEST(Rar3ChunkHeadTest, AWindowIsNoLargerThanRars) {
  constexpr uint64_t kFar = uint64_t{1} << 40;
  for (uint64_t more : {0U, 1U}) {
    std::string text;
    AppendRar3ChunkHead(text, {.window = kRar3Window + more}, kFar);
    Decoder decoder = {.left = text};
    EXPECT_EQ(
        TakeRar3ChunkHead(
            decoder, {.offset = kFar, .size = 1, .contents_size = kFar + 1})
            .ok(),
        more == 0);
  }
}

}  // namespace
}  // namespace refold
