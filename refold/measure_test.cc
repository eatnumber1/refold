// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/measure.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/checkpoint_meter.h"
#include "refold/core/testonly/answers.h"
#include "refold/hash.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr uint64_t kKibi = 1024;

absl::StatusOr<BlockReport> Measure(const bedrock::FileDescriptor &file,
                                    const Block &block,
                                    std::vector<uint64_t> spacings,
                                    const bedrock::TerminationFlag &stop = {},
                                    uint64_t memory_limit = uint64_t{1} << 30) {
  MemoryBudget memory(memory_limit);
  return MeasureBlock(
      file, block,
      {.spacings = std::move(spacings),
       .spool = {.directory = ::testing::TempDir(), .limit = 1024 * kKibi},
       .memory = &memory,
       .stop = &stop});
}

absl::StatusOr<BlockReport> Measure(std::string_view name,
                                    std::vector<uint64_t> spacings,
                                    const bedrock::TerminationFlag &stop = {}) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(file));
  RETURN_IF_ERROR(archive.blocks[0].status());
  return Measure(file, *archive.blocks[0], std::move(spacings), stop);
}

TEST(MeasureBlockTest, MeasuresOnlySpacingsShorterThanTheBlock) {
  ASSERT_OK_AND_ASSIGN(BlockReport report,
                       Measure("lzma.7z", {100'000, 700'000, 1'000'000}));
  EXPECT_EQ(report.checked_bytes, 700'000);
  EXPECT_EQ(report.decoder_memory, 65'536);
  EXPECT_GT(report.decode_cpu, absl::ZeroDuration());
  EXPECT_THAT(report.spacings,
              ElementsAre(AllOf(
                  Field(&SpacingReport::spacing, 100'000),
                  Field(&SpacingReport::index,
                        AllOf(Field(&IndexSize::checkpoints, 6),
                              Field(&IndexSize::full_window_bytes, 6 * 65'536),
                              Field(&IndexSize::needed_bytes, Gt(0)),
                              Field(&IndexSize::state_bytes, 6 * 16'304))))));
  const IndexSize &index = report.spacings[0].index;
  EXPECT_GT(index.largest_bytes, index.TotalBytes() / 6);
  EXPECT_LT(index.largest_bytes, index.TotalBytes() / 2);
}

TEST(MeasureBlockTest, StoredChunksNeedNoProbabilities) {
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure("stored.7z", {10'000}));
  // 100,000 random bytes: 9 checkpoints of the registers alone.
  ASSERT_EQ(report.spacings.size(), 1);
  EXPECT_EQ(report.spacings[0].index.checkpoints, 9);
  EXPECT_EQ(report.spacings[0].index.TotalBytes(), 9 * 48);
}

TEST(MeasureBlockTest, AddsUpTheStreamsOfBcj2) {
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure("bcj2.7z", {10'000}));
  // The code is shorter than the block by what the two other streams hold, and
  // each has the checkpoints of its own length.
  EXPECT_THAT(report.spacings,
              ElementsAre(Field(&SpacingReport::spacing, 10'000)));
  EXPECT_THAT(report.spacings[0].index.checkpoints,
              AllOf(Gt(10), ::testing::Lt(20)));
}

TEST(MeasureBlockTest, ABlockWithoutLzmaHasTheCostOfDecodingOnly) {
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure("ppmd.7z", {100'000}));
  EXPECT_EQ(report.checked_bytes, 600'000);
  EXPECT_THAT(report.spacings, IsEmpty());
}

TEST(MeasureBlockTest, ADamagedMemberIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("lzma.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  ASSERT_OK_AND_ASSIGN(uint32_t crc32, Present(block.members[1].crc32));
  block.members[1].crc32 = crc32 ^ 1;
  EXPECT_THAT(Measure(file, block, {}),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("CRC-32")));
  // One without a CRC is not checked, and is not counted as if it were.
  block.members[1].crc32.reset();
  EXPECT_THAT(Measure(file, block, {}),
              IsOkAndHolds(Field(&BlockReport::checked_bytes, 100'000)));
}

TEST(MeasureBlockTest, ABlockOfAnotherSizeThanItsHeaderSaysIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("copy.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  --block.coders[0].unpacked_size;
  EXPECT_THAT(Measure(file, block, {}), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(MeasureBlockTest, ABlockOfTheGreatestSizeIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("copy.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  block.coders[0].unpacked_size = ~uint64_t{0};
  EXPECT_THAT(Measure(file, block, {}), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(MeasureBlockTest, ABlockIsNotDecodedFarBeyondItsSize) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenTestFile("deflate.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  block.coders[0].unpacked_size = 1;
  EXPECT_THAT(Measure(file, block, {}),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("to 2 bytes")));
}

// Only then are the packed bytes those that zlib makes of the block's output.
TEST(MeasureBlockTest, RecompressesABlockOfDeflateAlone) {
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure("deflate.7z", {}));
  EXPECT_TRUE(report.zlib.has_value());
  ASSERT_OK_AND_ASSIGN(report, Measure("bcj_deflate.7z", {}));
  EXPECT_FALSE(report.zlib.has_value());
}

TEST(MeasureBlockTest, StopsWhenItIsToldTo) {
  bedrock::TerminationFlag stop;
  stop.Set();
  EXPECT_THAT(Measure("lzma.7z", {100'000}, stop),
              StatusIs(absl::StatusCode::kCancelled));
}

// The bytes that this thread has read so far.
absl::StatusOr<uint64_t> BytesRead() {
  ASSIGN_OR_RETURN(std::string text,
                   bedrock::ReadFileToString("/proc/thread-self/io"));
  uint64_t count = 0;
  std::vector<std::string_view> words =
      absl::StrSplit(text, absl::ByAnyChar(" \n"));
  if (words.size() < 2 || words[0] != "rchar:" ||
      !absl::SimpleAtoi(words[1], &count)) {
    return absl::InternalError(text);
  }
  return count;
}

TEST(MeasureBlockTest, ReadsEachPackedByteOnce) {
  // BCJ2 has four streams, two of them through LZMA decoders of their own.
  for (std::string_view name : {"lzma2.7z", "bcj2.7z", "ppmd.7z", "long.7z",
                                "deflate.7z", "deflate64.7z"}) {
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile(name));
    ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
    ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
    ASSERT_OK_AND_ASSIGN(uint64_t before, BytesRead());
    ASSERT_THAT(Measure(file, block, {10'000}), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t after, BytesRead());
    EXPECT_GE(after - before, block.packed_size) << name;
    // The file of the count is itself read, in less than this.
    EXPECT_LT(after - before, block.packed_size + 1000) << name;
  }
}

TEST(MeasureBlockTest, StopsInTheMiddleOfABlock) {
  bedrock::TerminationFlag stop;
  // It takes seconds to measure, and no longer to start this than that.
  std::thread stopper([&] { stop.Set(); });
  EXPECT_THAT(Measure("long.7z", {8 * 1024 * kKibi}, stop),
              StatusIs(absl::StatusCode::kCancelled));
  stopper.join();
}

TEST(MeasureBlockTest, HashesThePackedStreams) {
  ASSERT_OK_AND_ASSIGN(std::string noise,
                       bedrock::ReadFileToString(TestFilePath("noise.bin")));
  Blake3 hash;
  hash.Update(bedrock::BlobOf(noise));
  // Copy: the packed bytes are the member's.
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure("copy.7z", {}));
  EXPECT_THAT(report.packed_hashes, ElementsAre(hash.Hex()));
  EXPECT_THAT(report.members,
              ElementsAre(Field(&MemberReport::blake3, hash.Hex())));
  ASSERT_OK_AND_ASSIGN(report, Measure("bcj2.7z", {}));
  EXPECT_THAT(report.packed_hashes, ::testing::SizeIs(4));
}

TEST(MeasureBlockTest, WithTooLittleMemoryItLeavesOutZstdFirst) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("lzma.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  ASSERT_OK_AND_ASSIGN(BlockReport report, Measure(file, block, {100'000}));
  EXPECT_EQ(report.spacings[0].index.compressed_checkpoints, 6);
  constexpr uint64_t kMebi = 1024 * kKibi;
  ASSERT_OK_AND_ASSIGN(report, Measure(file, block, {100'000}, {}, 17 * kMebi));
  EXPECT_EQ(report.spacings[0].index.checkpoints, 6);
  EXPECT_EQ(report.spacings[0].index.compressed_checkpoints, 0);
  EXPECT_THAT(Measure(file, block, {100'000}, {}, kMebi),
              StatusIs(absl::StatusCode::kResourceExhausted));
}

TEST(SegmentTimesTest, DividesAStepInProportion) {
  // 1 s for each of the first two steps of 10, and 3 s for the 5 bytes left.
  std::vector<absl::Duration> time_up_to = {absl::ZeroDuration(),
                                            absl::Seconds(1), absl::Seconds(2),
                                            absl::Seconds(5)};
  EXPECT_THAT(
      SegmentTimes(time_up_to, 10, 25, 10),
      ElementsAre(absl::Seconds(1), absl::Seconds(1), absl::Seconds(3)));
  EXPECT_THAT(SegmentTimes(time_up_to, 10, 25, 15),
              ElementsAre(absl::Seconds(1.5), absl::Seconds(3.5)));
  EXPECT_THAT(
      SegmentTimes(time_up_to, 10, 25, 5),
      ElementsAre(absl::Seconds(0.5), absl::Seconds(0.5), absl::Seconds(0.5),
                  absl::Seconds(0.5), absl::Seconds(3)));
}

TEST(ParseSizeTest, TakesBinaryUnits) {
  EXPECT_THAT(ParseSize("4096"), IsOkAndHolds(4096));
  EXPECT_THAT(ParseSize("3KiB"), IsOkAndHolds(3 * kKibi));
  EXPECT_THAT(ParseSize("64MiB"), IsOkAndHolds(64 * kKibi * kKibi));
  EXPECT_THAT(ParseSize("1GiB"), IsOkAndHolds(kKibi * kKibi * kKibi));
  for (std::string_view bad : {"", "0", "MiB", "4MB", "-1",
                               "99999999999999999999", "17179869184GiB"}) {
    EXPECT_THAT(ParseSize(bad), StatusIs(absl::StatusCode::kInvalidArgument))
        << bad;
  }
}

}  // namespace
}  // namespace refold
