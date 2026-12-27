// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_raw.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/rar3_filters.h"
#include "refold/testonly/rar3_encoder.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::SizeIs;

std::string CallOf(uint32_t lead, uint32_t length) {
  return Rar3FilterCall{.number = 0,
                        .lead = lead,
                        .length = length,
                        .registers = {3},
                        .program = Rar3Program(Rar3Filter::kDelta)}
      .Bytes();
}

TEST(Rar3FilterGroupsTest, TakesWhatTheDecoderRuns) {
  Rar3FilterGroups groups;
  groups.Begin(1000, 500, /*solid=*/false);
  auto add = [&](uint32_t lead, uint32_t length, uint64_t place) {
    EXPECT_THAT(groups.Add(bedrock::BlobOf(CallOf(lead, length)), place),
                IsOk());
  };
  add(10, 100, 1000);
  // Over the same bytes.
  add(5, 100, 1005);
  // Of another length, within the last one, of nothing, and beyond the file.
  add(5, 99, 1005);
  add(5, 100, 1006);
  add(300, 0, 1006);
  add(300, 195, 1006);
  // Up to its end.
  add(200, 200, 1100);
  groups.Begin(1500, 10, /*solid=*/false);
  add(0, 10, 1500);
  add(1, 10, 1500);
  ASSERT_THAT(groups.groups(), SizeIs(3));
  EXPECT_EQ(groups.groups()[0].begin, 1010);
  EXPECT_EQ(groups.groups()[0].offset, 10);
  EXPECT_THAT(groups.groups()[0].uses, SizeIs(2));
  EXPECT_EQ(groups.groups()[1].begin, 1300);
  EXPECT_THAT(groups.groups()[1].uses, SizeIs(1));
  EXPECT_EQ(groups.groups()[2].begin, 1500);
  EXPECT_EQ(groups.groups()[2].offset, 0);
}

TEST(Rar3RawTest, PatchesMakeOneOfTheOther) {
  std::mt19937 random(1);
  for (int round = 0; round < 200; ++round) {
    std::vector<uint8_t> made(random() % 100);
    for (uint8_t &byte : made) byte = static_cast<uint8_t>(random());
    std::vector<uint8_t> raw = made;
    for (size_t i = random() % 10; i > 0 && !raw.empty(); --i) {
      raw[random() % raw.size()] = static_cast<uint8_t>(random());
    }
    std::vector<Rar3Patch> patches;
    AppendRar3Patches(1000, made, raw, patches);
    if (made == raw) {
      EXPECT_TRUE(patches.empty());
    }
    uint64_t end = 1000;
    for (const Rar3Patch &patch : patches) {
      ASSERT_GE(patch.begin, end);
      end = patch.begin + patch.bytes.size();
      ASSERT_LE(end, 1000 + raw.size());
      std::ranges::copy(patch.bytes, made.begin() + static_cast<ptrdiff_t>(
                                                        patch.begin - 1000));
    }
    EXPECT_EQ(made, raw);
  }
}

// Of filters and patches, with some of both cut by the ends of the read.
TEST(Rar3RawTest, AnyPartIsThatOfTheWhole) {
  constexpr size_t kSize = 1000;
  std::mt19937 random(1);
  std::string contents(kSize, '\0');
  for (char &byte : contents) byte = static_cast<char>(random());
  Rar3FilterGroups groups;
  groups.Begin(0, kSize, /*solid=*/false);
  for (uint32_t begin : {0U, 300U, 400U}) {
    ASSERT_THAT(groups.Add(bedrock::BlobOf(CallOf(0, 100)), begin), IsOk());
  }
  // A second one over the last bytes, which is done first.
  ASSERT_THAT(groups.Add(bedrock::BlobOf(CallOf(0, 100)), 400), IsOk());
  std::string raw = contents;
  for (size_t begin : {size_t{0}, size_t{300}, size_t{400}, size_t{400}}) {
    raw.replace(begin, 100,
                ApplyRar3Filter(Rar3Filter::kDelta, raw.substr(begin, 100),
                                static_cast<uint32_t>(begin), 3));
  }
  std::vector<Rar3Patch> patches = {{.begin = 90, .bytes = {1, 2, 3}},
                                    {.begin = 399, .bytes = {4, 5}},
                                    {.begin = 900, .bytes = {6}}};
  for (const Rar3Patch &patch : patches) {
    raw.replace(patch.begin, patch.bytes.size(),
                std::string(patch.bytes.begin(), patch.bytes.end()));
  }
  for (int i = 0; i < 2000; ++i) {
    size_t begin = i == 0 ? 0 : random() % (kSize + 1);
    size_t size = i == 0 ? kSize : random() % (kSize + 1 - begin);
    std::vector<uint8_t> part(size);
    ASSERT_THAT(
        ReadRar3Raw(*InMemory(contents), groups.groups(), patches, begin, part),
        IsOk());
    ASSERT_EQ(std::string(part.begin(), part.end()), raw.substr(begin, size))
        << begin;
  }
}

}  // namespace
}  // namespace refold
