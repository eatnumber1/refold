// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/sound_writer.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;

std::string Sound(size_t frames, size_t channels = 2) {
  return SoundBytes(MakeSound({.channels = channels, .frames = frames}));
}

// "" if there is none.
absl::StatusOr<std::string> RecordOf(std::string_view sound, size_t channels,
                                     size_t chunk_frames,
                                     bool is_deep = false) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  ASSIGN_OR_RETURN(
      bool is_written,
      WriteSound(*computing, {.chunk_frames = chunk_frames, .is_deep = is_deep},
                 *InMemory(sound), channels, file));
  if (!is_written) return "";
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(std::string_view record,
                                                  bool is_deep = false) {
  return OpenOwning(is_deep ? DeepSoundFunction() : SoundFunction(), "",
                    Own(InMemory(record)));
}

absl::StatusOr<std::string> Rebuild(std::string_view record,
                                    bool is_deep = false) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> sound, Open(record, is_deep));
  return ReadAll(*sound);
}

TEST(SoundPackTest, SoundOfAnyLengthComesBack) {
  for (bool is_deep : {false, true}) {
    for (size_t channels : {1U, 2U}) {
      for (size_t frames : {1U, 7U, 8U, 12U, 13U, 100U}) {
        std::string sound = Sound(frames, channels);
        ASSERT_OK_AND_ASSIGN(std::string record,
                             RecordOf(sound, channels, 8, is_deep));
        EXPECT_THAT(Rebuild(record, is_deep), IsOkAndHolds(sound)) << frames;
      }
    }
  }
}

TEST(SoundPackTest, TheDeepFormIsAnotherAndSmaller) {
  std::string sound = Sound(10'000);
  ASSERT_OK_AND_ASSIGN(std::string normal, RecordOf(sound, 2, 10'000));
  ASSERT_OK_AND_ASSIGN(std::string deep,
                       RecordOf(sound, 2, 10'000, /*is_deep=*/true));
  EXPECT_THAT(deep.size(), Lt(normal.size()));
  // Neither reads the other's.
  auto refuses = StatusIs(absl::StatusCode::kDataLoss);
  EXPECT_THAT(Rebuild(deep), refuses);
  EXPECT_THAT(Rebuild(normal, /*is_deep=*/true), refuses);
}

TEST(SoundPackTest, AnyPartCanBeReadAlone) {
  std::string sound = Sound(1'000);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(sound, 2, 300));
  for (size_t offset = 0; offset < sound.size(); offset += 331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(record));
    size_t size = std::min<size_t>(sound.size() - offset, 1'500);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(sound.substr(offset, size)));
  }
}

// How large the record is of a sound that was made `percent` as loud.
absl::StatusOr<size_t> RecordSize(size_t frames, int32_t percent) {
  std::vector<int16_t> samples = MakeSound({.frames = frames});
  for (int16_t &sample : samples) {
    sample = static_cast<int16_t>(sample * percent / 100);
  }
  ASSIGN_OR_RETURN(std::string record,
                   RecordOf(SoundBytes(samples), 2, frames));
  return record.size();
}

TEST(SoundPackTest, ValuesThatAreMissingAreWrittenIfTheySayMore) {
  // A short sound does not have each value, but that is by chance.
  EXPECT_THAT(RecordSize(4'000, 100), IsOkAndHolds(Lt(6'500U)));
  EXPECT_THAT(RecordSize(4'000, 270), IsOkAndHolds(Lt(7'800U)));
  EXPECT_THAT(RecordSize(60'000, 270), IsOkAndHolds(Lt(97'000U)));
}

TEST(SoundPackTest, WhatIsNoSoundIsRefused) {
  std::string sound = Sound(4);
  EXPECT_THAT(RecordOf("", 2, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound + "xx", 2, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound + "x", 1, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound, 0, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound, 4, 8), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound, 2, 0), IsOkAndHolds(""));
  EXPECT_THAT(RecordOf(sound, 2, size_t{1} << 40), IsOkAndHolds(""));
}

TEST(SoundPackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string sound = Sound(20);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(sound, 2, 10));
  size_t errors = 0;
  for (size_t i = 0; i < record.size(); ++i) {
    std::string damaged = record;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x10);
    absl::StatusOr<std::string> rebuilt = Rebuild(damaged);
    if (rebuilt.ok()) {
      // The last bits of a chunk may say nothing.
      EXPECT_EQ(*rebuilt, sound);
      continue;
    }
    ++errors;
    EXPECT_THAT(rebuilt, StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_GT(errors, record.size() - 16);
}

TEST(SoundPackTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(Sound(4), 2, 8));
  std::unique_ptr<const Function> function = SoundFunction();
  auto refuses = StatusIs(absl::StatusCode::kDataLoss);
  EXPECT_THAT(OpenOwning(*function, "x", Own(InMemory(record))), refuses);
  EXPECT_THAT(OpenOwning(*function, "", {}), refuses);
  EXPECT_THAT(
      OpenOwning(*function, "", Own(InMemory(record), InMemory(record))),
      refuses);
}

}  // namespace
}  // namespace refold
