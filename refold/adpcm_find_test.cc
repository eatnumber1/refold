// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_find.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_sound.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

std::string Sound(size_t frames, uint32_t seed = 1) {
  return AdpcmOf(
      MakeSound({.channels = 1, .frames = frames * 28, .seed = seed}));
}

// No byte of these can begin a frame.
std::string Other(size_t size) { return std::string(size, '\xEE'); }

absl::StatusOr<std::vector<AdpcmSound>> Find(std::string_view bytes) {
  return FindAdpcm(*InMemory(bytes));
}

TEST(AdpcmFindTest, SoundIsFoundWhereverItIs) {
  std::string sound = Sound(200);
  for (size_t before : {0U, 1U, 15U, 16U, (1U << 20) - 9, (1U << 20) - 1}) {
    EXPECT_THAT(
        Find(Other(before) + sound + Other(5)),
        IsOkAndHolds(ElementsAre(AdpcmSound{.offset = before, .size = 3200})))
        << before;
  }
}

TEST(AdpcmFindTest, SoundsBehindEachOtherAreApart) {
  // One of less than 1 KiB is given with the next.
  EXPECT_THAT(Find(Sound(100) + Sound(64, 2) + Sound(63, 3) + Sound(80, 4)),
              IsOkAndHolds(ElementsAre(
                  AdpcmSound{.offset = 0, .size = 1600},
                  AdpcmSound{.offset = 1600, .size = 1024},
                  AdpcmSound{.offset = 2624, .size = 1008 + 1280})));
}

TEST(AdpcmFindTest, ALongRunIsLookedAtInWindows) {
  // Of 1 MiB if no sound ends. The last one may be short.
  std::string endless = Sound(257).substr(0, 4'096);
  std::string sound;
  for (size_t i = 0; i < 256; ++i) sound += endless;
  EXPECT_THAT(
      Find(sound + endless.substr(0, 160)),
      IsOkAndHolds(ElementsAre(AdpcmSound{.offset = 0, .size = 1 << 20},
                               AdpcmSound{.offset = 1 << 20, .size = 160})));
  // No window parts a sound that says where it ends.
  EXPECT_THAT(
      Find(Sound(3'000) + Sound(3'000, 2) + Sound(200, 3)),
      IsOkAndHolds(ElementsAre(AdpcmSound{.offset = 0, .size = 48'000},
                               AdpcmSound{.offset = 48'000, .size = 48'000},
                               AdpcmSound{.offset = 96'000, .size = 3'200})));
  // What is no sound takes none with it.
  std::string small_numbers(size_t{1} << 20, '\4');
  EXPECT_THAT(Find(small_numbers + sound),
              IsOkAndHolds(
                  ElementsAre(AdpcmSound{.offset = 1 << 20, .size = 1 << 20})));
}

TEST(AdpcmFindTest, ManyZerosAreNoSound) {
  std::string sound = Sound(200);
  const std::string few(size_t{64} * 16, '\0');
  EXPECT_THAT(Find(few + sound + few + sound + few),
              IsOkAndHolds(ElementsAre(
                  AdpcmSound{.offset = 1024, .size = 3200},
                  AdpcmSound{.offset = 4224, .size = 1024 + 3200})));
  const std::string many = few + std::string(16, '\0');
  EXPECT_THAT(Find(sound + many + sound),
              IsOkAndHolds(ElementsAre(
                  AdpcmSound{.offset = 0, .size = 3200},
                  AdpcmSound{.offset = 3200 + 1040, .size = 3200})));
}

TEST(AdpcmFindTest, OtherDataIsNoSound) {
  EXPECT_THAT(Find(""), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Find("short"), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Find(Sound(127)), IsOkAndHolds(IsEmpty()));
  std::mt19937 random(5);
  std::string noise;
  std::string small_numbers;
  std::string quiet;
  for (size_t i = 0; i < 100'000; ++i) {
    noise.push_back(static_cast<char>(random()));
    small_numbers.push_back(static_cast<char>(random() % 8));
    quiet.push_back(static_cast<char>(i % 16 < 2    ? 0
                                      : i % 16 == 8 ? 0x31
                                                    : random() % 4));
  }
  EXPECT_THAT(Find(noise), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Find(small_numbers), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Find(quiet), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace refold
