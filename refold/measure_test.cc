// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/measure.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/checkpoint_meter.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr uint64_t kKibi = 1024;

absl::StatusOr<BlockReport> Measure(std::string_view name,
                                    std::vector<uint64_t> spacings,
                                    const bedrock::TerminationFlag &stop = {}) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(file));
  RETURN_IF_ERROR(archive.blocks[0].status());
  return MeasureBlock(file, *archive.blocks[0], spacings, stop);
}

TEST(MeasureBlockTest, MeasuresOnlySpacingsShorterThanTheBlock) {
  ASSERT_OK_AND_ASSIGN(BlockReport report,
                       Measure("lzma.7z", {100'000, 700'000, 1'000'000}));
  EXPECT_EQ(report.method, "LZMA");
  EXPECT_EQ(report.unpacked_size, 700'000);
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
  *block.members[1].crc32 ^= 1;
  bedrock::TerminationFlag stop;
  EXPECT_THAT(MeasureBlock(file, block, {}, stop),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("CRC-32")));
  // One without a CRC is not checked, and is not counted as if it were.
  block.members[1].crc32.reset();
  EXPECT_THAT(MeasureBlock(file, block, {}, stop),
              IsOkAndHolds(Field(&BlockReport::checked_bytes, 100'000)));
}

TEST(MeasureBlockTest, ABlockOfAnotherSizeThanItsHeaderSaysIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("copy.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  --block.coders[0].unpacked_size;
  bedrock::TerminationFlag stop;
  EXPECT_THAT(MeasureBlock(file, block, {}, stop),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(MeasureBlockTest, StopsInEitherPartWhenItIsToldTo) {
  bedrock::TerminationFlag stop;
  stop.Set();
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("lzma.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  BlockReport report = {.method = "LZMA",
                        .unpacked_size = block.unpacked_size(),
                        .resets = {},
                        .spacings = {}};
  EXPECT_THAT(MeasureCheckpoints(file, block, std::vector<uint64_t>{100'000},
                                 stop, report),
              StatusIs(absl::StatusCode::kCancelled));
  EXPECT_THAT(Measure("lzma.7z", {100'000}, stop),
              StatusIs(absl::StatusCode::kCancelled));
}

BlockReport Report(std::string method, uint64_t unpacked_size) {
  return {.method = std::move(method),
          .packed_size = 1024 * kKibi,
          .unpacked_size = unpacked_size,
          .decoder_memory = 512 * kKibi,
          .decode_cpu = absl::Seconds(2),
          .checked_bytes = unpacked_size,
          .resets = {},
          .spacings = {}};
}

TEST(SummaryTest, AddsUpTheBlocksOfEachMethod) {
  Summary summary({1024 * kKibi, 100});
  summary.AddArchive();
  BlockReport report = Report("LZMA2", 4096 * kKibi);
  report.resets = {.dictionary = 1, .state = 2, .longest_run = 2048 * kKibi};
  report.spacings = {{.spacing = 1024 * kKibi,
                      .index = {.checkpoints = 3,
                                .full_window_bytes = 3072 * kKibi,
                                .needed_bytes = 256 * kKibi,
                                .ranges = 10,
                                .range_table_bytes = 128 * kKibi,
                                .state_bytes = 128 * kKibi}}};
  summary.AddBlock(report);
  summary.AddBlock(report);
  summary.AddBlock(Report("PPMD", 512 * kKibi));
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 archives, 3 blocks measured, 8.5 MiB"));
  EXPECT_THAT(text,
              HasSubstr("| LZMA2 | 2 | 2.0 | 8.0 | 4.0 | 0.5 | 4.0 | 2 |\n"));
  EXPECT_THAT(text, HasSubstr("| 1 MiB | 1 | 33.33% | 5.88% |\n"));
  EXPECT_THAT(text, HasSubstr("| 100 B | 0 | 0.00% | 0.00% |\n"));
  EXPECT_THAT(text, HasSubstr("| 1 MiB | LZMA2 | 2 | 6 | 6.0 | 0.5 | 20 | "
                              "1.0 | 12.50% |\n"));
  EXPECT_THAT(text, HasSubstr("| LZMA2 | 2 | 4 | 2.0 |\n"));
}

TEST(SummaryTest, SaysWhatWasNotMeasuredWithoutNames) {
  Summary summary({kKibi});
  summary.AddFailure(absl::NotFoundError("/secret/name"));
  Block block = {
      .coders = {{.method = Method::kBzip2, .props = {}, .inputs = {}}},
      .inputs = {},
      .members = {}};
  summary.AddFailure(block, absl::UnimplementedError("x"));
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| NOT_FOUND | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| UNIMPLEMENTED (BZip2) | 1 |\n"));
  EXPECT_THAT(text, Not(HasSubstr("secret")));
  // Nothing was unpacked, which no share can be of.
  EXPECT_THAT(text, HasSubstr("| 1 KiB | 0 | - | - |\n"));
}

TEST(JsonTest, HasTheFiguresOfABlock) {
  BlockReport report = Report("LZMA", 2000);
  report.spacings = {{.spacing = 1000,
                      .index = {.checkpoints = 1,
                                .full_window_bytes = 1000,
                                .needed_bytes = 30,
                                .ranges = 2,
                                .range_table_bytes = 4,
                                .state_bytes = 5}}};
  EXPECT_THAT(
      BlockJson("a.7z", 3, report),
      AllOf(HasSubstr(R"({"archive":"a.7z","block":3,"method":"LZMA",)"),
            HasSubstr(R"("unpacked":2000,"checked":2000,)"),
            HasSubstr(R"("decode_cpu_seconds":2.000,)"),
            HasSubstr(R"("spacings":[{"spacing":1000,"checkpoints":1,)"),
            HasSubstr(R"("needed_bytes":30,"ranges":2,)"),
            HasSubstr(R"("index_bytes":39}]})")));
}

TEST(JsonTest, EscapesANameThatIsNotText) {
  // In the JSON each backslash of the escaped name is doubled.
  EXPECT_THAT(FailureJson("a\"\\\n\xFF", absl::NotFoundError("gone")),
              R"({"archive":"a\\\"\\\\\\n\\xff","error":"NOT_FOUND: gone"})");
  EXPECT_THAT(FailureJson("a", 2, absl::DataLossError("bad")),
              R"({"archive":"a","block":2,"error":"DATA_LOSS: bad"})");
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
