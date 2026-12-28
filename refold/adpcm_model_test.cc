// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_model.h"

#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/sound_model.h"
#include "refold/testonly/fake_sound.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;
using ::testing::SizeIs;

std::vector<uint8_t> BytesOf(const std::string &text) {
  return {text.begin(), text.end()};
}

std::vector<uint8_t> Sound(size_t samples) {
  return BytesOf(AdpcmOf(MakeSound({.channels = 1, .frames = samples})));
}

std::vector<uint8_t> Noise(size_t frames) {
  std::mt19937 random(7);
  std::vector<uint8_t> bytes(frames * kAdpcmFrameBytes);
  for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
  return bytes;
}

TEST(AdpcmModelTest, SoundTakesLess) {
  // Of these 32,000 bytes xz makes 28,340. The noise alone takes most of that.
  std::vector<uint8_t> frames = Sound(56'000);
  ASSERT_OK_AND_ASSIGN(std::string chunk, WriteAdpcmChunk(frames));
  EXPECT_THAT(chunk, SizeIs(Lt(20'500U)));
  EXPECT_THAT(ReadAdpcmChunk(chunk, frames.size() / kAdpcmFrameBytes),
              IsOkAndHolds(frames));
}

TEST(AdpcmModelTest, AnyBytesComeBack) {
  for (size_t frames : {0U, 1U, 2U, 300U}) {
    std::vector<uint8_t> bytes = Noise(frames);
    ASSERT_OK_AND_ASSIGN(std::string chunk, WriteAdpcmChunk(bytes));
    EXPECT_THAT(ReadAdpcmChunk(chunk, frames), IsOkAndHolds(bytes));
  }
}

TEST(AdpcmModelTest, IntegersComputeTheSame) {
  for (const std::vector<uint8_t> &frames : {Sound(6'000), Noise(100)}) {
    ASSERT_OK_AND_ASSIGN(std::string chunk, WriteAdpcmChunk(frames));
    EXPECT_THAT(WriteAdpcmChunk(frames, SoundNumbers::kSoft),
                IsOkAndHolds(chunk));
    EXPECT_THAT(ReadAdpcmChunk(chunk, frames.size() / kAdpcmFrameBytes,
                               SoundNumbers::kSoft),
                IsOkAndHolds(frames));
  }
}

TEST(AdpcmModelTest, WhatHasNoFormIsRefused) {
  std::vector<uint8_t> bytes = Noise(1);
  bytes.pop_back();
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(WriteAdpcmChunk(bytes), refuses);
  bytes.assign((kMostAdpcmFrames + 1) * kAdpcmFrameBytes, 0);
  EXPECT_THAT(WriteAdpcmChunk(bytes), refuses);
  EXPECT_THAT(ReadAdpcmChunk("abc", kMostAdpcmFrames + 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(AdpcmModelTest, AProcessorThatRoundsInAnotherWayIsRefused) {
  std::vector<uint8_t> frames = Noise(1);
  ASSERT_EQ(std::fesetround(FE_UPWARD), 0);
  auto written = WriteAdpcmChunk(frames);
  ASSERT_EQ(std::fesetround(FE_TONEAREST), 0);
  EXPECT_THAT(written, StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace refold
