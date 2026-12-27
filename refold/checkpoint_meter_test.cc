// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <cstdint>
#include <memory>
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
  absl::StatusOr<CheckpointMeter> meter = CheckpointMeter::Create(
      spacing, window, size, nullptr, std::move(on_checkpoint));
  EXPECT_THAT(meter, IsOk());
  return *std::move(meter);
}

// What bytes they are matters to a store alone.
void Read(CheckpointMeter &meter, uint64_t position, uint64_t distance,
          uint64_t length) {
  meter.OnRead(position, distance, std::vector<uint8_t>(length));
}

TEST(CheckpointMeterTest, AReadFromBeforeTheCheckpointIsNeeded) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  Read(meter, 150, 130, 10);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{20, 30}))));
  EXPECT_EQ(meter.index_size().needed_bytes, 10);
}

TEST(CheckpointMeterTest, WhatTheSegmentMadeItselfIsNotNeeded) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  Read(meter, 50, 50, 20);
  Read(meter, 150, 50, 10);
  // From 95 on, of which 5 bytes lie before the checkpoint.
  Read(meter, 160, 65, 20);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{95, 100}))));
}

TEST(CheckpointMeterTest, ACopyOfItselfReadsOnlyTheBytesBeforeIt) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 200, AppendTo(checkpoints));
  // The last three bytes before the checkpoint, over and over.
  Read(meter, 100, 3, 50);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{97, 100}))));
}

TEST(CheckpointMeterTest, AMatchOverACheckpointIsSplitThere) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(100, 1000, 300, AppendTo(checkpoints));
  Read(meter, 190, 190, 20);
  meter.Finish();
  EXPECT_THAT(checkpoints,
              ElementsAre(Pair(100, ElementsAre(ByteRange{0, 10})),
                          Pair(200, ElementsAre(ByteRange{10, 20}))));
}

TEST(CheckpointMeterTest, BytesReadTwiceCountOnceAndNeighboursAreOneRange) {
  Checkpoints checkpoints;
  CheckpointMeter meter = Meter(1000, 1000, 2000, AppendTo(checkpoints));
  Read(meter, 1000, 1000, 10);
  Read(meter, 1010, 1005, 10);
  Read(meter, 1020, 1005, 5);
  Read(meter, 1025, 625, 1);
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
  Read(meter, 310, 5, 1);
  meter.OnState(410, 1000);
  meter.Finish();
  EXPECT_EQ(meter.index_size().checkpoints, 4);
  EXPECT_EQ(meter.index_size().state_bytes, 1 + 10 + 100 + 100);
}

TEST(CheckpointMeterTest, AStateThatChangesTwiceAtACheckpointIsTheLast) {
  CheckpointMeter meter = Meter(100, 1000, 150);
  Read(meter, 100, 5, 1);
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
  Read(meter, 50, 50, 50);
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
    Read(meter, position, distance, length);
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

TEST(CheckpointMeterTest, KeepsTheSizeOfTheLargestCheckpoint) {
  CheckpointMeter meter = Meter(100, 1000, 350);
  Read(meter, 100, 50, 10);
  Read(meter, 200, 50, 30);
  Read(meter, 300, 50, 20);
  meter.Finish();
  // The bytes, and two numbers for where they are: a distance over 127 from
  // the start takes two bytes.
  EXPECT_EQ(meter.index_size().TotalBytes(), 60 + 2 + 3 + 3);
  EXPECT_EQ(meter.index_size().largest_bytes, 30 + 3);
}

TEST(CheckpointMeterTest, MovesACheckpointToAResetJustBeforeIt) {
  CheckpointMeter meter = Meter(100, 1000, 550);
  meter.OnState(0, 7);
  // 49 before the first checkpoint, 50 before the second, at the third, and
  // after the fourth.
  meter.OnDictionaryReset(51, 1);
  Read(meter, 110, 20, 5);
  meter.OnState(110, 7);
  meter.OnDictionaryReset(150, 1);
  Read(meter, 205, 10, 5);
  meter.OnState(205, 7);
  meter.OnDictionaryReset(300, 2);
  Read(meter, 400, 50, 5);
  meter.OnState(400, 7);
  meter.OnDictionaryReset(410, 1000);
  meter.OnState(420, 7);
  meter.Finish();
  const IndexSize &size = meter.index_size();
  EXPECT_EQ(size.checkpoints, 5);
  EXPECT_EQ(size.movable_checkpoints, 2);
  // The first and the third take only the state at their resets.
  uint64_t first = 5 + 2 + 1;
  EXPECT_EQ(size.TotalBytes() - size.moved_total_bytes, first - 1);
}

TEST(CheckpointMeterTest, CompressesTheNeededBytesOfEachCheckpoint) {
  absl::StatusOr<std::unique_ptr<NeededByteStore>> store =
      NeededByteStore::Create(100'000);
  ASSERT_THAT(store, IsOk());
  absl::StatusOr<CheckpointMeter> meter =
      CheckpointMeter::Create(10'000, 10'000, 30'000, store->get());
  ASSERT_THAT(meter, IsOk());
  std::mt19937 random(1);
  std::vector<uint8_t> noise(5'000);
  std::ranges::generate(noise, [&] { return static_cast<uint8_t>(random()); });
  // The first needs bytes that zstd can do nothing with, read twice and out of
  // order, the second as many that are all the same.
  std::span<const uint8_t> bytes = noise;
  meter->OnRead(10'000, 7'500, bytes.subspan(2'500));
  meter->OnRead(13'000, 13'000, bytes);
  meter->OnRead(20'000, 9'000, std::vector<uint8_t>(5'000));
  meter->Finish();
  const IndexSize &size = meter->index_size();
  EXPECT_EQ(size.needed_bytes, 10'000);
  EXPECT_EQ(size.compressed_checkpoints, 2);
  EXPECT_EQ(size.compressed_from_bytes, 10'000 + size.range_table_bytes);
  EXPECT_GT(size.compressed_bytes, 5'000);
  EXPECT_LT(size.compressed_bytes, 5'100);
}

TEST(CheckpointMeterTest, ACheckpointThatTheStoreCannotHoldIsNotCompressed) {
  absl::StatusOr<std::unique_ptr<NeededByteStore>> store =
      NeededByteStore::Create(1'000);
  ASSERT_THAT(store, IsOk());
  absl::StatusOr<CheckpointMeter> meter =
      CheckpointMeter::Create(10'000, 10'000, 30'000, store->get());
  ASSERT_THAT(meter, IsOk());
  Read(*meter, 10'000, 9'000, 5'000);
  // What the first gave up is there again for the second.
  Read(*meter, 20'000, 9'000, 500);
  meter->Finish();
  EXPECT_EQ(meter->index_size().needed_bytes, 5'500);
  EXPECT_EQ(meter->index_size().compressed_checkpoints, 1);
  EXPECT_LT(meter->index_size().compressed_from_bytes, 600);
}

TEST(CheckpointMeterTest, TheMetersOfAStreamShareTheStore) {
  absl::StatusOr<std::unique_ptr<NeededByteStore>> store =
      NeededByteStore::Create(8'000);
  ASSERT_THAT(store, IsOk());
  uint64_t compressed = 0;
  std::vector<CheckpointMeter> meters;
  for (int i = 0; i < 2; ++i) {
    absl::StatusOr<CheckpointMeter> meter =
        CheckpointMeter::Create(10'000, 10'000, 20'000, store->get());
    ASSERT_THAT(meter, IsOk());
    meters.push_back(*std::move(meter));
  }
  for (CheckpointMeter &meter : meters) Read(meter, 10'000, 9'000, 5'000);
  for (CheckpointMeter &meter : meters) {
    meter.Finish();
    compressed += meter.index_size().compressed_checkpoints;
  }
  // One of the two fits.
  EXPECT_EQ(compressed, 1);
}

}  // namespace
}  // namespace refold
