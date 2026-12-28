// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/adx_model.h"
#include "refold/chunk_table.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/testonly/test_sounds.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

std::string Sound(size_t frames) {
  return AdpcmOf(MakeSound({.channels = 1, .frames = frames * 28}));
}

absl::StatusOr<std::string> RecordOf(std::string_view sound,
                                     size_t chunk_frames) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(WriteAdpcm(*computing, {.chunk_frames = chunk_frames},
                             *InMemory(sound), file));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(std::string_view record) {
  return OpenOwning(AdpcmFunction(), "", Own(InMemory(record)));
}

TEST(AdpcmPackTest, AnyPartCanBeReadAlone) {
  std::string sound = Sound(100);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(sound, 30));
  for (size_t offset = 0; offset < sound.size(); offset += 331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(record));
    size_t size = std::min<size_t>(sound.size() - offset, 700);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(sound.substr(offset, size)));
  }
}

TEST(AdpcmPackTest, WhatIsNoSoundIsRefused) {
  std::string sound = Sound(4);
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(RecordOf("", 8), refuses);
  EXPECT_THAT(RecordOf(sound + "x", 8), refuses);
  EXPECT_THAT(RecordOf(sound, 0), refuses);
  EXPECT_THAT(RecordOf(sound, size_t{1} << 40), refuses);
}

TEST(AdpcmPackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string sound = Sound(20);
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(sound, 10));
  size_t errors = 0;
  for (size_t i = 0; i < record.size(); ++i) {
    std::string damaged = record;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x10);
    absl::StatusOr<std::unique_ptr<const Bytes>> opened = Open(damaged);
    absl::StatusOr<std::string> read =
        opened.ok() ? ReadAll(**opened) : opened.status();
    if (read.ok()) {
      // The last bits of a chunk may say nothing.
      EXPECT_EQ(*read, sound);
      continue;
    }
    ++errors;
    EXPECT_THAT(read, StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_GT(errors, record.size() - 16);
}

TEST(AdpcmPackTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(Sound(4), 8));
  std::unique_ptr<const Function> function = AdpcmFunction();
  auto refuses = StatusIs(absl::StatusCode::kDataLoss);
  EXPECT_THAT(OpenOwning(*function, "x", Own(InMemory(record))), refuses);
  EXPECT_THAT(OpenOwning(*function, "", {}), refuses);
  EXPECT_THAT(
      OpenOwning(*function, "", Own(InMemory(record), InMemory(record))),
      refuses);
}

absl::StatusOr<std::string> AdxRecordOf(const AdxFormat &format,
                                        std::string_view sound,
                                        size_t chunk_frames) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(WriteAdx(*computing, {.chunk_frames = chunk_frames}, format,
                           *InMemory(sound), file));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

TEST(AdxPackTest, AnyPartCanBeReadAlone) {
  constexpr AdxFormat kFormat = {.channels = 2, .last = 7334, .before = -3283};
  // The first frames are silent.
  ASSERT_OK_AND_ASSIGN(std::string file, ReadTestAdx(2));
  std::string sound = file.substr(kTestAdxHeaderBytes, 18 * size_t{200});
  ASSERT_OK_AND_ASSIGN(std::string record, AdxRecordOf(kFormat, sound, 60));
  for (size_t offset = 0; offset < sound.size(); offset += 331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened,
                         OpenOwning(AdxFunction(), "", Own(InMemory(record))));
    size_t size = std::min<size_t>(sound.size() - offset, 700);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(sound.substr(offset, size)));
  }
  // Neither form reads the other's.
  auto refuses = StatusIs(absl::StatusCode::kDataLoss);
  EXPECT_THAT(Open(record), refuses);
  ASSERT_OK_AND_ASSIGN(std::string other, RecordOf(Sound(4), 8));
  EXPECT_THAT(OpenOwning(AdxFunction(), "", Own(InMemory(other))), refuses);
}

// A record that nobody writes, with one chunk of so many bytes.
absl::StatusOr<std::string> OddRecord(std::string_view file_record,
                                      size_t chunk_bytes) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter table(file);
  absl::FixedArray<uint8_t> packed(chunk_bytes, uint8_t{0});
  RETURN_IF_ERROR(table.Add(0, 0, std::span<const uint8_t>(packed), "x"));
  RETURN_IF_ERROR(table.Finish(file_record).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

std::string FormatRecord(uint64_t channels, uint64_t last, uint64_t before) {
  std::string record;
  for (uint64_t number : {channels, last, before}) {
    AppendShortNumber(record, number);
  }
  return record;
}

TEST(AdxPackTest, ARecordThatNobodyWritesIsDamaged) {
  auto refuses = StatusIs(absl::StatusCode::kDataLoss);
  for (const std::string &format :
       {FormatRecord(0, 1, 1), FormatRecord(3, 1, 1),
        FormatRecord(1, 1 << 16, 1), FormatRecord(1, 1, 1 << 16),
        FormatRecord(1, 1, 1) + "x", std::string("a")}) {
    ASSERT_OK_AND_ASSIGN(std::string record, OddRecord(format, 36));
    EXPECT_THAT(OpenOwning(AdxFunction(), "", Own(InMemory(record))), refuses);
  }
  // Three frames of two channels.
  ASSERT_OK_AND_ASSIGN(std::string record,
                       OddRecord(FormatRecord(2, 1, 1), 54));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened,
                       OpenOwning(AdxFunction(), "", Own(InMemory(record))));
  EXPECT_THAT(ReadAll(*opened), refuses);
}

TEST(AdxPackTest, WhatIsNoSoundIsRefused) {
  const std::string sound(18 * size_t{4}, 'a');
  auto refuses = StatusIs(absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(AdxRecordOf({.channels = 2}, "", 2), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 2}, sound.substr(18), 2), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 2}, sound, 3), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 2}, sound, 0), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 2}, sound, size_t{1} << 40), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 0}, sound, 2), refuses);
  EXPECT_THAT(AdxRecordOf({.channels = 4}, sound, 4), refuses);
}

}  // namespace
}  // namespace refold
