// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_model.h"

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/hash.h"
#include "refold/sound_matches.h"
#include "refold/testonly/fake_sound.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;

struct NamedSound {
  std::string name;
  std::vector<int16_t> samples;
};
// Two channels each, or one of twice the length.
std::vector<NamedSound> Sounds(size_t samples) {
  std::vector<NamedSound> sounds = {
      {"notes", MakeSound({.frames = samples / 2})},
      {"too loud", MakeSound({.frames = samples / 2, .loudness = 90'000})},
      {"silence", std::vector<int16_t>(samples)},
      {"one value", std::vector<int16_t>(samples, 32'767)},
  };
  std::mt19937 random(5);
  std::vector<int16_t> noise(samples);
  for (int16_t &sample : noise) {
    sample = static_cast<int16_t>(random() & 0xFFFF);
  }
  sounds.push_back({"noise", noise});
  // As far from each other as there is, and at times not.
  for (size_t i = 0; i < samples; ++i) {
    noise[i] = i / 2 % 2 == 0 ? int16_t{-32'768} : int16_t{32'767};
    if (random() % 100 == 0) noise[i] = 0;
  }
  sounds.push_back({"extremes", std::move(noise)});
  std::vector<int16_t> click(samples);
  click[samples / 2] = -32'768;
  sounds.push_back({"a click", std::move(click)});
  return sounds;
}

TEST(SoundModelTest, AnySoundComesBack) {
  for (const NamedSound &sound : Sounds(20'000)) {
    for (size_t channels : {1U, 2U}) {
      SCOPED_TRACE(testing::Message() << sound.name << " " << channels);
      ASSERT_OK_AND_ASSIGN(SoundSettings settings,
                           FitSound(channels, sound.samples));
      ASSERT_OK_AND_ASSIGN(std::string chunk,
                           WriteSoundChunk(settings, channels, sound.samples));
      EXPECT_THAT(
          ReadSoundChunk(chunk, channels, sound.samples.size() / channels),
          IsOkAndHolds(sound.samples));
      // At worst it is a little more than the samples.
      EXPECT_THAT(chunk.size(), Lt(sound.samples.size() * 2 * 103 / 100));
    }
  }
}

TEST(SoundModelTest, SoundOfAnyLengthComesBack) {
  std::vector<int16_t> all = MakeSound({.frames = 40});
  for (size_t frames = 0; frames <= 40; ++frames) {
    std::vector<int16_t> samples = all;
    samples.resize(2 * frames);
    ASSERT_OK_AND_ASSIGN(std::string chunk, WriteSoundChunk({}, 2, samples));
    EXPECT_THAT(ReadSoundChunk(chunk, 2, frames), IsOkAndHolds(samples));
  }
}

// Stretches that any distance back may have, the nearest one too.
SoundSettings AnySettings(uint32_t keep, size_t channels, size_t frames) {
  std::mt19937 random(keep);
  SoundSettings settings = {.keep = keep, .matches = {}};
  for (size_t channel = 0; channel < channels; ++channel) {
    for (size_t at = 0; at < frames; at += kSoundBlock) {
      SoundMatches &matches = settings.matches[channel].emplace_back();
      if (at == 0) continue;
      matches[0] = static_cast<uint32_t>(at);
      matches[1] = kSoundMatchReach + 1;
      matches[2] = static_cast<uint32_t>(4 + random() % (at - 3));
    }
  }
  return settings;
}

// So what is written does not hang on the processor.
TEST(SoundModelTest, IntegersAloneWriteAndReadTheSame) {
  constexpr size_t kFrames = 2'500;
  uint32_t keep = 0;
  for (const NamedSound &sound : Sounds(2 * kFrames)) {
    SCOPED_TRACE(sound.name);
    SoundSettings settings = AnySettings(keep++ % kSoundKeeps, 2, kFrames);
    ASSERT_OK_AND_ASSIGN(std::string chunk,
                         WriteSoundChunk(settings, 2, sound.samples));
    EXPECT_THAT(
        WriteSoundChunk(settings, 2, sound.samples, SoundNumbers::kSoft),
        IsOkAndHolds(chunk));
    EXPECT_THAT(ReadSoundChunk(chunk, 2, kFrames, SoundNumbers::kSoft),
                IsOkAndHolds(sound.samples));
  }
}

// Two tones and noise, by integers alone, so that it is the same everywhere.
std::vector<int16_t> PinnedSound(size_t channels, size_t frames) {
  std::mt19937 random(7);
  std::array<int32_t, 2> last = {3'000, -1'000};
  std::array<int32_t, 2> before = {0, 500};
  std::vector<int16_t> samples;
  for (size_t i = 0; i < frames; ++i) {
    for (size_t tone = 0; tone < 2; ++tone) {
      int32_t next =
          (last[tone] * (tone == 0 ? 507 : 380)) / 256 - before[tone];
      before[tone] = last[tone];
      last[tone] = std::clamp(next, -8'000, 8'000);
    }
    for (size_t channel = 0; channel < channels; ++channel) {
      int32_t sample = last[0] + last[1] / (channel == 0 ? 1 : 3) +
                       static_cast<int32_t>(random() % 16);
      samples.push_back(static_cast<int16_t>(sample));
    }
  }
  return samples;
}

// What is written hangs on every number that a reader uses, for they share the
// code. So if it is another one, records that are stored cannot be read. Never
// change these hashes.
TEST(SoundModelTest, TheFormNeverChanges) {
  // Longer than a filter keeps before it moves what it has.
  constexpr size_t kFrames = 9'000;
  struct Pin {
    size_t channels;
    uint32_t keep;
    std::string_view hash;
  };
  for (const Pin &pin : {
           Pin{1, 0,
               "3fca8cae470a95c754b2d1ca79636d1243068530a34fe84c552b6a2d173d02a"
               "2"},
           Pin{2, 0,
               "c7f0b7d84d5d8377a1801cd2e2c94d518235d533fcaa116b6daf3a8d7681dfc"
               "d"},
           Pin{2, 1,
               "41deac8f32c50cdef2f4f01fd94969f93ffdbd889b3dd63083766c06f9c3b62"
               "2"},
           Pin{2, 2,
               "d112ae673f17e749ea21505b4b8a90ec4d050aeadd45eea98903c708b52fbce"
               "9"},
           Pin{2, 3,
               "a61e4a6c896a52feab4d4abb89b455521d03e9a437d10c42fb16d8f7ab1f785"
               "0"},
       }) {
    std::vector<int16_t> samples = PinnedSound(pin.channels, kFrames);
    ASSERT_OK_AND_ASSIGN(
        std::string chunk,
        WriteSoundChunk(AnySettings(pin.keep, pin.channels, kFrames),
                        pin.channels, samples));
    Blake3 hash;
    hash.Update(bedrock::BlobOf(chunk));
    EXPECT_EQ(hash.Hex(), pin.hash) << pin.channels << " " << pin.keep;
  }
}

TEST(SoundModelTest, NotesTakeLittleMoreThanTheirNoise) {
  constexpr size_t kFrames = 40'000;
  // The noise has 41 values, which is 5.4 bits.
  std::vector<int16_t> samples = MakeSound({.frames = kFrames});
  ASSERT_OK_AND_ASSIGN(std::string chunk, WriteSoundChunk({}, 2, samples));
  EXPECT_THAT(chunk.size() * 8, Lt(kFrames * 2 * 6));
}

TEST(SoundModelTest, WhatComesAgainIsFound) {
  constexpr size_t kFrames = 60'000;
  // No filter foresees noise.
  std::vector<int16_t> samples =
      MakeSound({.frames = kFrames, .loudness = 0, .noise = 3'000});
  std::vector<int16_t> once(samples.begin(), samples.begin() + kFrames);
  for (size_t i = kFrames; i < 2 * kFrames; ++i) {
    // Not the same, but alike.
    samples[i] = static_cast<int16_t>(samples[i - kFrames] * 3 / 4);
  }
  ASSERT_OK_AND_ASSIGN(SoundSettings settings, FitSound(2, samples));
  // From some block on, all are 30,000 back.
  EXPECT_EQ(settings.matches[0][20][0], kFrames / 2);
  EXPECT_EQ(settings.matches[1][20][0], kFrames / 2);
  ASSERT_OK_AND_ASSIGN(std::string twice,
                       WriteSoundChunk(settings, 2, samples));
  ASSERT_OK_AND_ASSIGN(std::string alone, WriteSoundChunk({}, 2, once));
  EXPECT_THAT(twice.size(), Lt(alone.size() * 13 / 10));
}

TEST(SoundModelTest, DamagedDataIsAnErrorOrOtherSamples) {
  constexpr size_t kFrames = 5'000;
  std::vector<int16_t> samples = MakeSound({.frames = kFrames});
  ASSERT_OK_AND_ASSIGN(std::string chunk,
                       WriteSoundChunk(AnySettings(0, 2, kFrames), 2, samples));
  std::mt19937 random(1);
  size_t errors = 0;
  for (size_t i = 0; i < 60; ++i) {
    std::string damaged = chunk;
    for (size_t j = i % 7; j < damaged.size(); j += 1 + random() % 400) {
      damaged[j] = static_cast<char>(random());
    }
    if (i % 3 == 0) damaged.resize(random() % damaged.size());
    absl::StatusOr<std::vector<int16_t>> read =
        ReadSoundChunk(damaged, 2, kFrames);
    if (read.ok()) {
      EXPECT_EQ(read->size(), 2 * kFrames);
      continue;
    }
    EXPECT_THAT(read, StatusIs(absl::StatusCode::kDataLoss));
    ++errors;
  }
  // A stretch before the beginning.
  EXPECT_GT(errors, 0U);
}

TEST(SoundModelTest, WhatHasNoFormIsRefused) {
  std::vector<int16_t> samples(12);
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(WriteSoundChunk({}, 0, samples), refuses);
  EXPECT_THAT(WriteSoundChunk({}, 3, samples), refuses);
  EXPECT_THAT(WriteSoundChunk({.keep = kSoundKeeps, .matches = {}}, 2, samples),
              refuses);
  samples.pop_back();
  EXPECT_THAT(WriteSoundChunk({}, 2, samples), refuses);
  EXPECT_THAT(ReadSoundChunk("abc", 3, 5),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReadSoundChunk("abc", 2, kMostSoundFrames + 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(SoundModelTest, AProcessorThatRoundsInAnotherWayIsRefused) {
  std::vector<int16_t> samples(12);
  ASSERT_EQ(std::fesetround(FE_UPWARD), 0);
  auto written = WriteSoundChunk({}, 2, samples);
  ASSERT_EQ(std::fesetround(FE_TONEAREST), 0);
  EXPECT_THAT(written, StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace refold
