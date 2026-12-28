// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/gate.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

// Seven bytes with a room of 6: two whole blocks of 3 and one of 1.
constexpr std::string_view kOriginal = "abcdefg";
constexpr size_t kRoom = 6;

Comparison CompareWith(const Bytes &rebuilt, size_t room_size = kRoom) {
  std::vector<uint8_t> room(room_size);
  return Compare(MemoryBytes(std::string(kOriginal)), rebuilt, room);
}

TEST(CompareTest, SameBytesGiveTheEvidence) {
  for (size_t room : {2U, 3U, 6U, 14U, 100U}) {
    Comparison comparison =
        CompareWith(MemoryBytes(std::string(kOriginal)), room);
    EXPECT_THAT(comparison.same, testing::Optional(testing::Property(
                                     &SameBytes::size, kOriginal.size())))
        << room;
    EXPECT_THAT(comparison.original, IsOk());
    EXPECT_THAT(comparison.rebuilt, IsOk());
  }
}

TEST(CompareTest, EmptyObjectsAreTheSame) {
  std::vector<uint8_t> room(kRoom);
  EXPECT_THAT(Compare(MemoryBytes(""), MemoryBytes(""), room).same,
              testing::Ne(std::nullopt));
}

TEST(CompareTest, FindsOneBitAtEachOffset) {
  for (size_t at = 0; at < kOriginal.size(); ++at) {
    std::string rebuilt(kOriginal);
    rebuilt[at] ^= 1;
    Comparison comparison = CompareWith(MemoryBytes(rebuilt));
    EXPECT_EQ(comparison.same, std::nullopt) << at;
    EXPECT_THAT(comparison.original, IsOk());
    EXPECT_THAT(comparison.rebuilt, StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CompareTest, FindsAnObjectThatIsShorterOrLonger) {
  for (std::string_view rebuilt : {"", "abcdef", "abcdefgh"}) {
    Comparison comparison = CompareWith(MemoryBytes(std::string(rebuilt)));
    EXPECT_EQ(comparison.same, std::nullopt) << rebuilt;
    EXPECT_THAT(comparison.rebuilt, StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CompareTest, SaysWhichOfTheTwoCouldNotBeRead) {
  Comparison comparison =
      CompareWith(MemoryBytes(std::string(kOriginal), /*bad=*/6));
  EXPECT_EQ(comparison.same, std::nullopt);
  EXPECT_THAT(comparison.original, IsOk());
  EXPECT_THAT(comparison.rebuilt, StatusIs(absl::StatusCode::kUnavailable));

  std::vector<uint8_t> room(kRoom);
  comparison = Compare(MemoryBytes(std::string(kOriginal), /*bad=*/6),
                       MemoryBytes(std::string(kOriginal)), room);
  EXPECT_EQ(comparison.same, std::nullopt);
  EXPECT_THAT(comparison.original, StatusIs(absl::StatusCode::kUnavailable));
}

// Says that it filled the buffer, and leaves it as it was.
class FillsNothing : public Bytes {
 public:
  explicit FillsNothing(uint64_t size);
  uint64_t size() const override;
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override;

 private:
  uint64_t size_;
};
FillsNothing::FillsNothing(uint64_t size) : size_(size) {}
uint64_t FillsNothing::size() const { return size_; }
absl::Status FillsNothing::ReadAt(uint64_t /*offset*/,
                                  std::span<uint8_t> /*out*/) const {
  return absl::OkStatus();
}

TEST(CompareTest, WhatTheRoomHeldBeforeIsNotTakenForWhatWasRead) {
  std::string original = "abcabc";
  std::vector<uint8_t> room(original.begin(), original.end());
  EXPECT_EQ(Compare(MemoryBytes(original), FillsNothing(6), room).same,
            std::nullopt);
}

TEST(CompareTest, AnEmptyOriginalIsNotTheSameAsAnObjectWithBytes) {
  std::vector<uint8_t> room(kRoom);
  EXPECT_EQ(Compare(MemoryBytes(""), MemoryBytes("a"), room).same,
            std::nullopt);
}

TEST(CompareTest, RefusesToCompareWithoutRoom) {
  Comparison comparison =
      CompareWith(MemoryBytes(std::string(kOriginal)), /*room_size=*/1);
  EXPECT_EQ(comparison.same, std::nullopt);
  EXPECT_THAT(comparison.original,
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
