// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;

// Checkpoints with their needed ranges, in the order they were completed.
using Checkpoints = std::vector<std::pair<uint64_t, std::vector<ByteRange>>>;

CheckpointMeter::CheckpointCallback AppendTo(Checkpoints &checkpoints) {
  return [&checkpoints](uint64_t position, std::span<const ByteRange> ranges) {
    checkpoints.emplace_back(
        position, std::vector<ByteRange>(ranges.begin(), ranges.end()));
  };
}

CheckpointMeter Meter(
    uint64_t spacing, uint64_t window, uint64_t size,
    CheckpointMeter::CheckpointCallback on_checkpoint =
        [](uint64_t, std::span<const ByteRange>) {}) {
  absl::StatusOr<CheckpointMeter> meter =
      CheckpointMeter::Create(spacing, window, size, std::move(on_checkpoint));
  EXPECT_THAT(meter, IsOk());
  return *std::move(meter);
}

TEST(CheckpointMeterTest, AReadFromBeforeTheCheckpointIsNeeded) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  meter.OnRead(150, 130, 10);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{20, 30}))));
  EXPECT_EQ(meter.index_size().needed_bytes, 10);
}

TEST(CheckpointMeterTest, WhatTheSegmentMadeItselfIsNotNeeded) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  meter.OnRead(50, 50, 20);
  meter.OnRead(150, 50, 10);
  // From 95 on, of which 5 bytes lie before the checkpoint.
  meter.OnRead(160, 65, 20);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{95, 100}))));
}

TEST(CheckpointMeterTest, ACopyOfItselfReadsOnlyTheBytesBeforeIt) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  // The last three bytes before the checkpoint, over and over.
  meter.OnRead(100, 3, 50);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{97, 100}))));
}

TEST(CheckpointMeterTest, AMatchOverACheckpointIsSplitThere) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 300, AppendTo(checkpoints));
  meter.OnRead(190, 190, 20);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{0, 10})),
                          Pair(200, ElementsAre(ByteRange{10, 20}))));
}

TEST(CheckpointMeterTest, BytesReadTwiceCountOnceAndNeighboursAreOneRange) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(1000, 1000, 2000, AppendTo(checkpoints));
  meter.OnRead(1000, 1000, 10);
  meter.OnRead(1010, 1005, 10);
  meter.OnRead(1020, 1005, 5);
  meter.OnRead(1025, 625, 1);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(
                  1000, ElementsAre(ByteRange{0, 20}, ByteRange{400, 401}))));
  EXPECT_EQ(meter.index_size().needed_bytes, 21);
  EXPECT_EQ(meter.index_size().ranges, 2);
  // 0 and 20, then 380, which takes two bytes, and 1.
  EXPECT_EQ(meter.index_size().range_table_bytes, 5);
}

TEST(CheckpointMeterTest, ACheckpointThatNothingReadsBackFromStoresItsState) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 201, AppendTo(checkpoints));
  meter.OnState(0, 7);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, IsEmpty()), Pair(200, IsEmpty())));
  EXPECT_EQ(meter.index_size().state_bytes, 14);
  EXPECT_EQ(meter.index_size().TotalBytes(), 14);
}

TEST(CheckpointMeterTest, ACheckpointStoresTheStateOfItsPlace) {
  CheckpointMeter meter = Meter(100, 1000, 450);
  meter.OnState(0, 1);
  meter.OnState(150, 10);
  // A checkpoint just where the state changes has the new one.
  meter.OnState(300, 100);
  meter.OnRead(310, 5, 1);
  meter.OnState(410, 1000);
  meter.Finish();
  EXPECT_EQ(meter.index_size().checkpoints, 4);
  EXPECT_EQ(meter.index_size().state_bytes, 1 + 10 + 100 + 100);
}

TEST(CheckpointMeterTest, AStateThatChangesTwiceAtACheckpointIsTheLast) {
  CheckpointMeter meter = Meter(100, 1000, 150);
  meter.OnRead(100, 5, 1);
  meter.OnState(100, 1);
  meter.OnState(100, 10);
  meter.Finish();
  EXPECT_EQ(meter.index_size().state_bytes, 10);
}

TEST(CheckpointMeterTest, AWindowThatDoesNotFitInMemoryIsAnError) {
  constexpr uint64_t kHuge = uint64_t{1} << 62;
  EXPECT_THAT(CheckpointMeter::Create(100, kHuge, kHuge),
              StatusIs(absl::StatusCode::kResourceExhausted));
}

TEST(CheckpointMeterTest, AStreamNoLongerThanTheSpacingHasNoCheckpoint) {
  CheckpointMeter meter = Meter(100, 1000, 100);
  meter.OnRead(50, 50, 50);
  meter.Finish();
  EXPECT_EQ(meter.index_size(), IndexSize());
}

// The archive of DESIGN.md's table, in MiB: 1,027 long, a dictionary of 64.
TEST(CheckpointMeterTest, CountsTheCheckpointsAndFullWindowsOfTheDesign) {
  auto measure = [](uint64_t spacing) {
    CheckpointMeter meter = Meter(spacing, 64, 1027);
    meter.Finish();
    return std::pair(meter.index_size().checkpoints,
                     meter.index_size().full_window_bytes);
  };
  EXPECT_THAT(measure(16), Pair(64, 4000));
  EXPECT_THAT(measure(64), Pair(16, 1024));
  EXPECT_THAT(measure(256), Pair(4, 256));
}

TEST(CheckpointMeterTest, AgreesWithOneFlagForEachByte) {
  constexpr uint64_t kSize = 20'000;
  constexpr uint64_t kWindow = 1'500;
  constexpr uint64_t kSpacing = 777;
  std::mt19937 random(1);
  Checkpoints checkpoints;
  CheckpointMeter meter =
      Meter(kSpacing, kWindow, kSize, AppendTo(checkpoints));
  std::vector<std::vector<bool>> needed((kSize - 1) / kSpacing + 1,
                                        std::vector<bool>(kSize));
  uint64_t position = 1;
  while (position < kSize) {
    uint64_t distance = 1 + random() % std::min(position, kWindow);
    uint64_t length = std::min<uint64_t>(1 + random() % 273, kSize - position);
    meter.OnRead(position, distance, length);
    for (uint64_t i = position; i < position + length; ++i) {
      uint64_t segment = i / kSpacing;
      if (i - distance < segment * kSpacing) {
        needed[segment][i - distance] = true;
      }
    }
    position += length + random() % 40;
  }
  meter.Finish();

  ASSERT_EQ(checkpoints.size(), needed.size() - 1);
  uint64_t needed_bytes = 0;
  for (uint64_t segment = 1; segment < needed.size(); ++segment) {
    std::vector<bool> flags(kSize);
    for (const ByteRange &range : checkpoints[segment - 1].second) {
      for (uint64_t i = range.begin; i < range.end; ++i) flags[i] = true;
    }
    EXPECT_EQ(checkpoints[segment - 1].first, segment * kSpacing);
    EXPECT_EQ(flags, needed[segment]) << "segment " << segment;
    needed_bytes += static_cast<uint64_t>(std::ranges::count(flags, true));
  }
  EXPECT_EQ(meter.index_size().needed_bytes, needed_bytes);
}

}  // namespace
}  // namespace refold
