// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/spool.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// Counts the bytes that are read.
class Counted : public ByteSource {
 public:
  Counted(const Bytes &bytes, uint64_t &count)
      : source_(bytes), count_(count) {}
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    // Never all that is asked for at once.
    constexpr size_t kMost = 100'000;
    ASSIGN_OR_RETURN(size_t count,
                     source_.Read(out.first(std::min(out.size(), kMost))));
    count_ += count;
    return count;
  }

 private:
  BytesSource source_;
  uint64_t &count_;
};

class SpoolTest : public testing::Test {
 protected:
  // A spool of `size` bytes over `content`, which cannot be read at `bad`.
  absl::StatusOr<std::unique_ptr<const Bytes>> Make(
      const std::string &content, uint64_t size,
      std::optional<size_t> bad = std::nullopt) {
    content_ = std::make_unique<MemoryBytes>(content, bad);
    return Spool(testing::TempDir(), size,
                 [&]() -> absl::StatusOr<std::unique_ptr<ByteSource>> {
                   ++opened_;
                   return std::make_unique<Counted>(*content_, decoded_);
                 });
  }

  static std::string Text(size_t size) {
    std::string text;
    for (int i = 0; text.size() < size; ++i) text += std::to_string(i);
    text.resize(size);
    return text;
  }

  std::unique_ptr<MemoryBytes> content_;
  int opened_ = 0;
  uint64_t decoded_ = 0;
};

TEST_F(SpoolTest, DecodesOnceWhateverTheOrderOfTheReads) {
  std::string text = Text(3'000'001);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Make(text, text.size()));
  EXPECT_EQ(bytes->size(), text.size());
  EXPECT_EQ(opened_, 0);
  EXPECT_THAT(ReadText(*bytes, 1'500'000, 10),
              IsOkAndHolds(text.substr(1'500'000, 10)));
  // Not to the end.
  EXPECT_LT(decoded_, 2'000'000);
  EXPECT_THAT(ReadText(*bytes, 7, 10), IsOkAndHolds(text.substr(7, 10)));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(text));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(text));
  EXPECT_EQ(opened_, 1);
  EXPECT_EQ(decoded_, text.size());
  EXPECT_THAT(ReadText(*bytes, text.size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(SpoolTest, MayHaveNoBytes) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Make("", 0));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(""));
}

TEST_F(SpoolTest, HasNoMoreThanItsSize) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Make("abcdef", 3));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("abc"));
}

TEST_F(SpoolTest, AStreamThatEndsTooEarlyIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Make("abc", 4));
  EXPECT_THAT(ReadAll(*bytes), StatusIs(absl::StatusCode::kDataLoss,
                                        HasSubstr("after 3 bytes, not 4")));
  EXPECT_THAT(ReadText(*bytes, 0, 3), IsOkAndHolds("abc"));
}

TEST_F(SpoolTest, WhatLiesBeforeDamageCanBeRead) {
  std::string text = Text(500'000);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Make(text, text.size(), 250'000));
  EXPECT_THAT(ReadText(*bytes, 249'000, 1'000),
              IsOkAndHolds(text.substr(249'000, 1'000)));
  EXPECT_THAT(ReadText(*bytes, 249'000, 1'001),
              testing::Not(::absl_testing::IsOk()));
  EXPECT_THAT(ReadText(*bytes, 0, 250'000),
              IsOkAndHolds(text.substr(0, 250'000)));
}

TEST_F(SpoolTest, DoesNotDecodeUpToTheSameDamageAgain) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Make("abc", 9));
  EXPECT_THAT(ReadText(*bytes, 5, 1), StatusIs(absl::StatusCode::kDataLoss));
  int opened = opened_;
  EXPECT_THAT(ReadText(*bytes, 5, 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReadText(*bytes, 8, 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_EQ(opened_, opened);
  EXPECT_THAT(ReadText(*bytes, 0, 3), IsOkAndHolds("abc"));
}

TEST_F(SpoolTest, SaysWhereItCannotWrite) {
  EXPECT_THAT(Spool("/nowhere", 1, nullptr),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace refold
