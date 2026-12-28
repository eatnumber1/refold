// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_model.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/sensor_fit.h"
#include "refold/sensor_step.h"
#include "refold/testonly/fake_photo.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Lt;
using ::testing::SizeIs;

std::string Pack(size_t width, std::span<const uint16_t> samples,
                 bool has_lenses = false) {
  std::optional<SensorModel> model = FitSensorModel(width, samples, has_lenses);
  if (!model.has_value()) {
    ADD_FAILURE() << "no model";
    return "";
  }
  return WriteSensorChunk(*model, width, samples);
}

void ExpectComesBack(size_t width, const std::vector<uint16_t> &samples) {
  for (bool has_lenses : {false, true}) {
    EXPECT_THAT(ReadSensorChunk(Pack(width, samples, has_lenses), width,
                                samples.size() / width, has_lenses),
                IsOkAndHolds(Eq(samples)));
  }
}

// As much as the noise takes, which nobody can foresee.
double NoiseBits(const FakeSensor &sensor, std::span<const uint16_t> samples) {
  double bits = 0;
  for (uint16_t sample : samples) {
    double light = std::max(sample - 512.0, 0.0) + 20;
    double deviation = sensor.noise * std::sqrt(light) / sensor.step;
    bits += std::log2(deviation *
                      std::sqrt(2 * std::numbers::pi * std::numbers::e));
  }
  return bits;
}

class SensorPictureTest
    : public ::testing::TestWithParam<std::tuple<uint32_t, double>> {};

TEST_P(SensorPictureTest, ComesBackFromLittleMoreThanItsNoise) {
  FakeSensor sensor = {.width = 1000,
                       .rows = 256,
                       .step = std::get<0>(GetParam()),
                       .noise = std::get<1>(GetParam())};
  std::vector<uint16_t> samples = MakeSensorPicture(sensor);
  std::string packed = Pack(sensor.width, samples);
  EXPECT_THAT(static_cast<double>(packed.size() * 8),
              Lt(1.06 * NoiseBits(sensor, samples)));
  EXPECT_THAT(ReadSensorChunk(packed, sensor.width, sensor.rows),
              IsOkAndHolds(Eq(samples)));
}

INSTANTIATE_TEST_SUITE_P(Sensors, SensorPictureTest,
                         ::testing::Combine(::testing::Values(1, 4),
                                            ::testing::Values(1, 3)));

TEST(SensorModelTest, WhatIsUnderOtherLensesSavesSpace) {
  FakeSensor sensor = {
      .width = 1000, .rows = 256, .noise = 0.5, .has_lenses = true};
  std::vector<uint16_t> samples = MakeSensorPicture(sensor);
  std::string packed = Pack(sensor.width, samples, /*has_lenses=*/true);
  EXPECT_THAT(packed.size(), Lt(Pack(sensor.width, samples).size() * 9 / 10));
  EXPECT_THAT(ReadSensorChunk(packed, sensor.width, sensor.rows,
                              /*has_lenses=*/true),
              IsOkAndHolds(Eq(samples)));
}

// Where most samples are easily foreseen, a few must not count for more than
// all others. They did once, and it took 138,104 bytes.
TEST(SensorModelTest, SamplesForeseenWithTooSmallAnErrorDoNotSpoilTheModel) {
  FakeSensor sensor = {
      .width = 1000, .rows = 256, .noise = 0.5, .has_lenses = true};
  EXPECT_THAT(
      Pack(sensor.width, MakeSensorPicture(sensor), /*has_lenses=*/true).size(),
      Lt(133'000));
}

TEST(SensorModelTest, SmallPicturesComeBack) {
  std::mt19937 random(1);
  for (size_t width = 2; width < 20; ++width) {
    for (size_t rows = 0; rows < 17; ++rows) {
      std::vector<uint16_t> samples(width * rows);
      for (uint16_t &sample : samples) sample = random() % 32'768;
      ExpectComesBack(width, samples);
    }
  }
}

// What no sensor takes: samples that jump as far as they can, where nothing may
// overflow.
TEST(SensorModelTest, WildPicturesComeBack) {
  constexpr size_t kWidth = 64;
  constexpr size_t kRows = 40;
  std::mt19937 random(1);
  using Maker = uint32_t (*)(size_t x, size_t y, uint32_t number);
  const std::vector<Maker> kMakers = {
      [](size_t, size_t, uint32_t) { return 0U; },
      [](size_t, size_t, uint32_t) { return 1U; },
      [](size_t x, size_t, uint32_t) { return x % 2 == 0 ? 0U : 1U; },
      [](size_t x, size_t y, uint32_t) {
        return (x / 2 + y) % 2 == 0 ? 0U : 1U;
      },
      [](size_t x, size_t y, uint32_t) {
        return (x / 2 + y / 2) % 2 == 0 ? 0U : 1U;
      },
      [](size_t, size_t y, uint32_t) { return y / 7 % 2 == 0 ? 0U : 1U; },
      [](size_t, size_t, uint32_t number) { return number % 2; },
      [](size_t, size_t, uint32_t number) {
        return number % 1000 == 0 ? 1U : 0U;
      },
  };
  for (Maker maker : kMakers) {
    std::vector<uint16_t> samples;
    for (size_t i = 0; i < kWidth * kRows; ++i) {
      uint32_t is_high =
          maker(i % kWidth, i / kWidth, static_cast<uint32_t>(random()));
      samples.push_back(is_high == 0 ? 0 : kMostSensorSample);
    }
    ExpectComesBack(kWidth, samples);
  }
}

// Any sound weights give the samples back, however bad they are.
TEST(SensorModelTest, AnySoundModelGivesTheSamplesBack) {
  FakeSensor sensor = {.width = 50, .rows = 20};
  std::vector<uint16_t> samples = MakeSensorPicture(sensor);
  std::mt19937 random(1);
  auto between = [&](int32_t least, int32_t most) {
    return least + static_cast<int32_t>(
                       random() % static_cast<uint32_t>(most - least + 1));
  };
  for (int i = 0; i < 200; ++i) {
    SensorModel model = {.has_lenses = i % 2 == 1};
    // With all of its weights a set comes near the most that is sound.
    const int32_t most = model.has_lenses ? 51 : 102;
    model.black = between(0, kMostSensorSample);
    for (int32_t &limit : model.limits) limit = between(-10, 1000);
    for (auto &set : model.weights) {
      for (SensorWeights &weights : set) {
        for (int16_t &weight : weights.samples) {
          weight = static_cast<int16_t>(between(-most, most));
        }
        if (model.has_lenses) {
          for (int16_t &weight : weights.lens) {
            weight = static_cast<int16_t>(between(-28, 28));
          }
        }
        weights.more = between(-(1 << 26), 1 << 26);
        for (int16_t &weight : weights.errors) {
          weight = static_cast<int16_t>(between(-170, 170));
        }
        ASSERT_TRUE(weights.AreSound());
      }
    }
    EXPECT_THAT(ReadSensorChunk(WriteSensorChunk(model, sensor.width, samples),
                                sensor.width, sensor.rows, model.has_lenses),
                IsOkAndHolds(Eq(samples)));
  }
}

TEST(SensorModelTest, TheLargestWeightsAreSoundAndNoLarger) {
  SensorWeights weights;
  weights.samples[0] = -2048;
  weights.samples[39] = 2048;
  EXPECT_TRUE(weights.AreSound());
  weights.samples[1] = 1;
  EXPECT_FALSE(weights.AreSound());
  weights.samples[1] = 0;
  weights.lens[71] = -1;
  EXPECT_FALSE(weights.AreSound());
  weights.samples[39] = 2047;
  EXPECT_TRUE(weights.AreSound());
  weights.samples = {};
  weights.errors[0] = -4096;
  weights.errors[24] = std::numeric_limits<int16_t>::min();
  weights.errors[25] = std::numeric_limits<int16_t>::max();
  EXPECT_TRUE(weights.AreSound());
  weights.errors[23] = 1;
  EXPECT_FALSE(weights.AreSound());
  weights.errors = {};
  weights.more = (1 << 26) + 1;
  EXPECT_FALSE(weights.AreSound());
  weights.more = -weights.more;
  EXPECT_FALSE(weights.AreSound());
}

TEST(SensorModelTest, AModelThatCouldOverflowIsRefused) {
  SensorModel model;
  model.weights[5][3].samples.fill(std::numeric_limits<int16_t>::max());
  // It writes nothing with that weight, as there is one row.
  std::vector<uint16_t> samples = {1, 2};
  EXPECT_THAT(ReadSensorChunk(WriteSensorChunk(model, 2, samples), 2, 1),
              StatusIs(absl::StatusCode::kDataLoss));

  SensorModel lenses = {.has_lenses = true};
  EXPECT_THAT(ReadSensorChunk(WriteSensorChunk(lenses, 2, samples), 2, 1, true),
              IsOkAndHolds(Eq(samples)));
  lenses.weights[6][3].lens[0] = 4097;
  EXPECT_THAT(ReadSensorChunk(WriteSensorChunk(lenses, 2, samples), 2, 1, true),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(SensorModelTest, ZerosAtTheEndTakeNoSpace) {
  FakeSensor sensor = {.width = 200, .rows = 100};
  std::vector<uint16_t> samples = MakeSensorPicture(sensor);
  std::string packed = Pack(sensor.width, samples);
  for (uint16_t &sample : samples) sample = static_cast<uint16_t>(sample * 4);
  EXPECT_THAT(Pack(sensor.width, samples), SizeIs(packed.size()));
  ExpectComesBack(sensor.width, samples);
}

TEST(SensorModelTest, SamplesOf16BitsAreRefusedUnlessTheyEndInAZero) {
  EXPECT_THAT(FitSensorModel(2, std::vector<uint16_t>{0x8000, 1}),
              Eq(std::nullopt));
  ExpectComesBack(2, {0xFFFE, 0x8000, 0, 2});
}

TEST(SensorModelTest, DamageGivesSamplesOrAnError) {
  FakeSensor sensor = {.width = 40, .rows = 10};
  std::string packed = Pack(sensor.width, MakeSensorPicture(sensor));
  size_t read = 0;
  auto try_one = [&](std::string_view damaged) {
    absl::StatusOr<std::vector<uint16_t>> samples =
        ReadSensorChunk(damaged, sensor.width, sensor.rows);
    if (samples.ok()) {
      ++read;
      EXPECT_THAT(*samples, SizeIs(sensor.width * sensor.rows));
    } else {
      EXPECT_THAT(samples, StatusIs(absl::StatusCode::kDataLoss));
    }
  };
  for (size_t i = 0; i < packed.size(); ++i) {
    std::string damaged = packed;
    damaged[i] = static_cast<char>(damaged[i] ^ (1 << i % 8));
    try_one(damaged);
    try_one(std::string_view(packed).substr(0, i));
  }
  EXPECT_GT(read, 0U);
}

TEST(SensorModelTest, SizesThatNoPictureHasAreRefused) {
  std::string packed = Pack(2, std::vector<uint16_t>{1, 2});
  for (auto [width, rows] : std::to_array<std::pair<size_t, size_t>>(
           {{0, 1},
            {1, 2},
            {kMostSensorWidth + 1, 1},
            {2, kMostSensorSamples / 2 + 1},
            {2, std::numeric_limits<size_t>::max()}})) {
    EXPECT_THAT(ReadSensorChunk(packed, width, rows),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

}  // namespace
}  // namespace refold
