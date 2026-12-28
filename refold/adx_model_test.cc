// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adx_model.h"

#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/sound_model.h"
#include "refold/testonly/test_sounds.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;
using ::testing::SizeIs;

// As FindAdx has it of the test files.
AdxFormat FormatOf(uint32_t channels) {
  return {.channels = channels, .last = 7334, .before = -3283};
}

// The frames of a test file.
absl::StatusOr<std::vector<uint8_t>> Sound(uint32_t channels) {
  ASSIGN_OR_RETURN(std::string file, ReadTestAdx(channels));
  return std::vector<uint8_t>(
      file.begin() + kTestAdxHeaderBytes,
      file.end() - static_cast<ptrdiff_t>(kTestAdxEndBytes));
}

std::vector<uint8_t> Noise(size_t frames) {
  std::mt19937 random(7);
  std::vector<uint8_t> bytes(frames * kAdxFrameBytes);
  for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
  return bytes;
}

TEST(AdxModelTest, SoundTakesLess) {
  // xz makes 92% of the one and 86% of the other.
  for (auto [channels, most] : {std::pair{1U, 70U}, std::pair{2U, 50U}}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> frames, Sound(channels));
    ASSERT_OK_AND_ASSIGN(std::string chunk,
                         WriteAdxChunk(FormatOf(channels), frames));
    EXPECT_THAT(chunk, SizeIs(Lt(frames.size() * most / 100)));
    EXPECT_THAT(
        ReadAdxChunk(FormatOf(channels), chunk, frames.size() / kAdxFrameBytes),
        IsOkAndHolds(frames));
  }
}

TEST(AdxModelTest, AnyBytesComeBack) {
  for (AdxFormat format :
       {FormatOf(1), FormatOf(2),
        AdxFormat{.channels = 2, .last = -32'768, .before = -32'768},
        AdxFormat{.channels = 1, .last = 32'767, .before = 32'767}}) {
    for (size_t frames : {0U, 2U, 4U, 300U}) {
      std::vector<uint8_t> bytes = Noise(frames);
      ASSERT_OK_AND_ASSIGN(std::string chunk, WriteAdxChunk(format, bytes));
      EXPECT_THAT(ReadAdxChunk(format, chunk, frames), IsOkAndHolds(bytes));
    }
  }
}

TEST(AdxModelTest, IntegersComputeTheSame) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> sound, Sound(2));
  sound.resize(200 * kAdxFrameBytes);
  for (const std::vector<uint8_t> &frames : {sound, Noise(100)}) {
    ASSERT_OK_AND_ASSIGN(std::string chunk, WriteAdxChunk(FormatOf(2), frames));
    EXPECT_THAT(WriteAdxChunk(FormatOf(2), frames, SoundNumbers::kSoft),
                IsOkAndHolds(chunk));
    EXPECT_THAT(ReadAdxChunk(FormatOf(2), chunk, frames.size() / kAdxFrameBytes,
                             SoundNumbers::kSoft),
                IsOkAndHolds(frames));
  }
}

TEST(AdxModelTest, WhatHasNoFormIsRefused) {
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(WriteAdxChunk(FormatOf(0), Noise(2)), refuses);
  EXPECT_THAT(WriteAdxChunk(FormatOf(3), Noise(3)), refuses);
  EXPECT_THAT(WriteAdxChunk(FormatOf(2), Noise(3)), refuses);
  EXPECT_THAT(WriteAdxChunk(FormatOf(1), Noise(kMostAdxFrames + 1)), refuses);
  EXPECT_THAT(ReadAdxChunk(FormatOf(1), "abc", kMostAdxFrames + 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(AdxModelTest, AProcessorThatRoundsInAnotherWayIsRefused) {
  std::vector<uint8_t> frames = Noise(1);
  ASSERT_EQ(std::fesetround(FE_UPWARD), 0);
  auto written = WriteAdxChunk(FormatOf(1), frames);
  ASSERT_EQ(std::fesetround(FE_TONEAREST), 0);
  EXPECT_THAT(written, StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace refold
