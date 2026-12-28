// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_model.h"

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/hash.h"
#include "refold/sound_deep_model.h"
#include "refold/sound_matches.h"
#include "refold/testonly/fake_sound.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;

// The two forms that sound is stored in.
struct Form {
  std::string_view name;
  absl::StatusOr<std::string> (*write)(const SoundSettings &, size_t,
                                       std::span<const int16_t>, SoundNumbers);
  absl::StatusOr<std::vector<int16_t>> (*read)(std::string_view, size_t, size_t,
                                               SoundNumbers);
  // How many samples are tried of each sound, and with integers.
  size_t samples;
  size_t soft_samples;
};
class SoundFormTest : public testing::TestWithParam<Form> {
 protected:
  static absl::StatusOr<std::string> Write(
      const SoundSettings &settings, size_t channels,
      std::span<const int16_t> samples,
      SoundNumbers numbers = SoundNumbers::kExact) {
    return GetParam().write(settings, channels, samples, numbers);
  }
  static absl::StatusOr<std::vector<int16_t>> Read(
      std::string_view chunk, size_t channels, size_t frames,
      SoundNumbers numbers = SoundNumbers::kExact) {
    return GetParam().read(chunk, channels, frames, numbers);
  }
};
INSTANTIATE_TEST_SUITE_P(
    All, SoundFormTest,
    testing::Values(
        Form{"Normal", WriteSoundChunk, ReadSoundChunk, 20'000, 5'000},
        Form{"Deep", WriteDeepSoundChunk, ReadDeepSoundChunk, 6'000, 1'000}),
    [](const auto &form) { return std::string(form.param.name); });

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

TEST_P(SoundFormTest, AnySoundComesBack) {
  for (const NamedSound &sound : Sounds(GetParam().samples)) {
    for (size_t channels : {1U, 2U}) {
      SCOPED_TRACE(testing::Message() << sound.name << " " << channels);
      ASSERT_OK_AND_ASSIGN(SoundSettings settings,
                           FitSound(channels, sound.samples));
      ASSERT_OK_AND_ASSIGN(std::string chunk,
                           Write(settings, channels, sound.samples));
      EXPECT_THAT(Read(chunk, channels, sound.samples.size() / channels),
                  IsOkAndHolds(sound.samples));
      // At worst it is a little more than the samples.
      EXPECT_THAT(chunk.size(), Lt(sound.samples.size() * 2 * 103 / 100));
    }
  }
}

TEST_P(SoundFormTest, SoundOfAnyLengthComesBack) {
  std::vector<int16_t> all = MakeSound({.frames = 40});
  for (size_t frames = 0; frames <= 40; ++frames) {
    std::vector<int16_t> samples = all;
    samples.resize(2 * frames);
    ASSERT_OK_AND_ASSIGN(std::string chunk, Write({}, 2, samples));
    EXPECT_THAT(Read(chunk, 2, frames), IsOkAndHolds(samples));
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
TEST_P(SoundFormTest, IntegersAloneWriteAndReadTheSame) {
  const size_t frames = GetParam().soft_samples / 2;
  uint32_t keep = 0;
  for (const NamedSound &sound : Sounds(2 * frames)) {
    SCOPED_TRACE(sound.name);
    SoundSettings settings = AnySettings(keep++ % kSoundKeeps, 2, frames);
    ASSERT_OK_AND_ASSIGN(std::string chunk, Write(settings, 2, sound.samples));
    EXPECT_THAT(Write(settings, 2, sound.samples, SoundNumbers::kSoft),
                IsOkAndHolds(chunk));
    EXPECT_THAT(Read(chunk, 2, frames, SoundNumbers::kSoft),
                IsOkAndHolds(sound.samples));
  }
}

// The sounds above are over before the deep form copies its first stretch.
TEST(SoundModelTest, IntegersAloneCopyLikeStretchesTheSame) {
  constexpr size_t kLast = 400;
  constexpr size_t kFrames = kSoundBlock + kLast;
  // Noise, so that only a copy foresees what comes again.
  std::vector<int16_t> samples =
      MakeSound({.frames = kFrames, .loudness = 0, .noise = 3'000});
  // One stretch comes again as it was, and one nearly, so that what each says
  // is weighed. The third is not like it.
  constexpr SoundMatches kBacks = {2'000, 1'000, 500, 0};
  for (size_t i = 2 * kSoundBlock; i < 2 * kFrames; ++i) {
    int16_t sample = samples[i - 2 * kBacks[0]];
    samples[i - 2 * kBacks[1]] =
        static_cast<int16_t>(sample * 3 / 4 + samples[i - 2 * kBacks[1]] / 8);
    samples[i] = sample;
  }
  SoundSettings settings;
  for (std::vector<SoundMatches> &matches : settings.matches) {
    matches = {SoundMatches{}, kBacks};
  }
  ASSERT_OK_AND_ASSIGN(std::string chunk,
                       WriteDeepSoundChunk(settings, 2, samples));
  EXPECT_THAT(WriteDeepSoundChunk(settings, 2, samples, SoundNumbers::kSoft),
              IsOkAndHolds(chunk));
  EXPECT_THAT(ReadDeepSoundChunk(chunk, 2, kFrames, SoundNumbers::kSoft),
              IsOkAndHolds(samples));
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

// Longer than the longest filter and what it keeps before it moves that.
TEST(SoundModelTest, TheDeepFormNeverChanges) {
  struct Pin {
    size_t channels;
    uint32_t keep;
    size_t frames;
    std::string_view hash;
  };
  for (const Pin &pin :
       {Pin{1, 0, 9'000,
            "87204175a5af9a1e91945c2005c0d0d7a9c9d4905a6f914c32391c8859dd8a5a"},
        Pin{2, 1, 9'000,
            "35f443b9e75ce07b271edcbb81ec650be4647b02fd013b7fdb666f2a3187de6e"},
        Pin{2, 2, 9'000,
            "8e34a662b8c27ef7398b9238fcc1739b4d30b186136822a87bc9d64a9dfefe0b"},
        Pin{2, 3, 9'000,
            "f116898ca61505ba2aa130c95c1d27a289b626cd71cedd779d22f28db2f4022"
            "2"},
        // Long enough for the largest table, and for one of twice that.
        Pin{2, 0, 35'000,
            "b368f7db1fff7dc2222ec14fa989ba54f5aebe5db209d5c330ae49b8cb5eded"
            "c"}}) {
    std::vector<int16_t> samples = PinnedSound(pin.channels, pin.frames);
    ASSERT_OK_AND_ASSIGN(
        std::string chunk,
        WriteDeepSoundChunk(AnySettings(pin.keep, pin.channels, pin.frames),
                            pin.channels, samples));
    Blake3 hash;
    hash.Update(bedrock::BlobOf(chunk));
    EXPECT_EQ(hash.Hex(), pin.hash) << pin.channels << " " << pin.keep;
    EXPECT_THAT(ReadDeepSoundChunk(chunk, pin.channels, pin.frames),
                IsOkAndHolds(samples));
  }
}

TEST(SoundModelTest, TheDeepFormIsSmaller) {
  for (const FakeSound &fake :
       {FakeSound{.frames = 12'000}, FakeSound{.channels = 1, .frames = 12'000},
        FakeSound{.frames = 12'000, .loudness = 3'000, .noise = 2}}) {
    std::vector<int16_t> samples = MakeSound(fake);
    ASSERT_OK_AND_ASSIGN(SoundSettings settings,
                         FitSound(fake.channels, samples));
    ASSERT_OK_AND_ASSIGN(std::string normal,
                         WriteSoundChunk(settings, fake.channels, samples));
    ASSERT_OK_AND_ASSIGN(std::string deep,
                         WriteDeepSoundChunk(settings, fake.channels, samples));
    EXPECT_THAT(deep.size(), Lt(normal.size()));
  }
}

TEST(SoundModelTest, NotesTakeLittleMoreThanTheirNoise) {
  constexpr size_t kFrames = 40'000;
  // The noise has 41 values, which is 5.4 bits.
  std::vector<int16_t> samples = MakeSound({.frames = kFrames});
  ASSERT_OK_AND_ASSIGN(std::string chunk, WriteSoundChunk({}, 2, samples));
  EXPECT_THAT(chunk.size() * 8, Lt(kFrames * 2 * 6));
}

TEST(SoundModelTest, SilenceAtTheStartDoesNotChooseTheSettings) {
  constexpr size_t kFrames = size_t{1} << 16;
  std::vector<int16_t> samples =
      MakeSound({.channels = 1, .frames = kFrames, .noise = 2'000});
  samples.insert(samples.begin(), kFrames, 0);
  ASSERT_OK_AND_ASSIGN(SoundSettings settings, FitSound(1, samples));
  // Noise is foreseen best by weights that forget slowly.
  EXPECT_GT(settings.keep, 0);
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

TEST_P(SoundFormTest, DamagedDataIsAnErrorOrOtherSamples) {
  const size_t frames = GetParam().samples / 4;
  std::vector<int16_t> samples = MakeSound({.frames = frames});
  ASSERT_OK_AND_ASSIGN(std::string chunk,
                       Write(AnySettings(0, 2, frames), 2, samples));
  std::mt19937 random(1);
  size_t errors = 0;
  for (size_t i = 0; i < 60; ++i) {
    std::string damaged = chunk;
    for (size_t j = i % 7; j < damaged.size(); j += 1 + random() % 400) {
      damaged[j] = static_cast<char>(random());
    }
    if (i % 3 == 0) damaged.resize(random() % damaged.size());
    absl::StatusOr<std::vector<int16_t>> read = Read(damaged, 2, frames);
    if (read.ok()) {
      EXPECT_EQ(read->size(), 2 * frames);
      continue;
    }
    EXPECT_THAT(read, StatusIs(absl::StatusCode::kDataLoss));
    ++errors;
  }
  // A stretch before the beginning.
  EXPECT_GT(errors, 0U);
}

TEST_P(SoundFormTest, WhatHasNoFormIsRefused) {
  std::vector<int16_t> samples(12);
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(Write({}, 0, samples), refuses);
  EXPECT_THAT(Write({}, 3, samples), refuses);
  EXPECT_THAT(Write({.keep = kSoundKeeps, .matches = {}}, 2, samples), refuses);
  samples.pop_back();
  EXPECT_THAT(Write({}, 2, samples), refuses);
  EXPECT_THAT(Read("abc", 3, 5), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(Read("abc", 2, kMostSoundFrames + 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(SoundFormTest, AProcessorThatRoundsInAnotherWayIsRefused) {
  std::vector<int16_t> samples(12);
  ASSERT_EQ(std::fesetround(FE_UPWARD), 0);
  auto written = Write({}, 2, samples);
  ASSERT_EQ(std::fesetround(FE_TONEAREST), 0);
  EXPECT_THAT(written, StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace refold
