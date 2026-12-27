// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/survey.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/cd_image_scanner.h"
#include "refold/checkpoint_meter.h"
#include "refold/measure.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::SizeIs;

struct Surveyed {
  Json archive;
  std::vector<Json> blocks;
};

absl::StatusOr<Surveyed> Survey(const bedrock::FileDescriptor &file,
                                uint64_t memory_limit = uint64_t{1} << 30,
                                uint64_t spool_limit = uint64_t{1} << 30,
                                std::string spool = ::testing::TempDir()) {
  MemoryBudget memory(memory_limit);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {
      .spacings = {100'000},
      .spool = {.directory = std::move(spool), .limit = spool_limit},
      .memory = &memory,
      .stop = &stop};
  Surveyed surveyed;
  ASSIGN_OR_RETURN(surveyed.archive,
                   SurveyArchive(file, options,
                                 {.find_block = [](size_t) { return Json(); },
                                  .on_block =
                                      [&](size_t block, const Json &record) {
                                        EXPECT_EQ(block,
                                                  surveyed.blocks.size());
                                        surveyed.blocks.push_back(record);
                                        return absl::OkStatus();
                                      }}));
  return surveyed;
}

absl::StatusOr<Surveyed> Survey(std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  return Survey(file);
}

TEST(SurveyArchiveTest, DescribesAnArchiveItsBlocksAndTheirMembers) {
  ASSERT_OK_AND_ASSIGN(Surveyed lzma, Survey("lzma.7z"));
  EXPECT_EQ(lzma.archive["blocks"], 1);
  EXPECT_EQ(lzma.archive["solid"], true);
  EXPECT_EQ(lzma.archive["encrypted"], false);
  EXPECT_EQ(lzma.archive["files"], 2);
  EXPECT_EQ(lzma.archive["content_id"].get<std::string>().size(), 64);
  ASSERT_THAT(lzma.blocks, SizeIs(1));
  const Json &block = lzma.blocks[0];
  EXPECT_EQ(block["method"], "LZMA");
  EXPECT_EQ(block["coders"][0]["dictionary"], 65'536);
  EXPECT_EQ(block["coders"][0]["lc"], 3);
  EXPECT_EQ(block["coders"][0]["pb"], 2);
  EXPECT_EQ(block["checked"], 700'000);
  EXPECT_EQ(block["spacings"][0]["checkpoints"], 6);
  ASSERT_THAT(block["members"], SizeIs(2));
  EXPECT_EQ(block["members"][0]["type"], "unknown");
  EXPECT_EQ(block["members"][1]["type"], "text");
  EXPECT_EQ(block["members"][1]["size"], 600'000);

  ASSERT_OK_AND_ASSIGN(Surveyed separate, Survey("separate.7z"));
  EXPECT_EQ(separate.archive["solid"], false);
  EXPECT_THAT(separate.blocks, SizeIs(2));
  // The same members have the same hashes in any archive.
  EXPECT_EQ(separate.blocks[1]["members"][0]["blake3"],
            block["members"][1]["blake3"]);
  EXPECT_NE(separate.archive["content_id"], lzma.archive["content_id"]);
}

TEST(SurveyArchiveTest, RecordsTheSettingsOfOtherCoders) {
  ASSERT_OK_AND_ASSIGN(Surveyed ppmd, Survey("ppmd.7z"));
  EXPECT_EQ(ppmd.blocks[0]["coders"][0]["order"], 6);
  EXPECT_EQ(ppmd.blocks[0]["coders"][0]["memory"], 16 << 20);
  ASSERT_OK_AND_ASSIGN(Surveyed delta, Survey("delta.7z"));
  EXPECT_THAT(delta.blocks[0].dump(), ::testing::HasSubstr("\"distance\":4"));
}

TEST(SurveyArchiveTest, GoesIntoArchivesInsideArchives) {
  ASSERT_OK_AND_ASSIGN(Surveyed outer, Survey("nested_twice.7z"));
  const Json &nested = outer.blocks[0]["members"][0];
  EXPECT_EQ(nested["type"], "7z");
  EXPECT_FALSE(outer.blocks[0]["members"][1].contains("archive"));
  const Json &members = nested["archive"]["block_records"][0]["members"];
  ASSERT_THAT(members, SizeIs(3));
  // As if they were measured by themselves.
  ASSERT_OK_AND_ASSIGN(Surveyed separate, Survey("separate.7z"));
  EXPECT_EQ(members[1]["archive"]["content_id"],
            separate.archive["content_id"]);
  EXPECT_EQ(members[1]["archive"]["block_records"][1]["members"],
            separate.blocks[1]["members"]);
  ASSERT_OK_AND_ASSIGN(Surveyed copy, Survey("copy.7z"));
  EXPECT_EQ(members[0]["archive"]["content_id"], copy.archive["content_id"]);
}

TEST(SurveyArchiveTest, HasTheFiguresOfTheReport) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("lzma2.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  ASSERT_OK_AND_ASSIGN(BlockReport report,
                       MeasureBlock(file, block,
                                    {.spacings = {100'000},
                                     .spool = {.directory = "/", .limit = 0},
                                     .memory = &memory,
                                     .stop = &stop}));
  const IndexSize &index = report.spacings[0].index;
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(file));
  const Json &json = surveyed.blocks[0]["spacings"][0];
  EXPECT_EQ(json["spacing"], 100'000);
  EXPECT_EQ(json["checkpoints"], index.checkpoints);
  EXPECT_EQ(json["full_window_bytes"], index.full_window_bytes);
  EXPECT_EQ(json["needed_bytes"], index.needed_bytes);
  EXPECT_EQ(json["ranges"], index.ranges);
  EXPECT_EQ(json["range_table_bytes"], index.range_table_bytes);
  EXPECT_EQ(json["state_bytes"], index.state_bytes);
  EXPECT_EQ(json["index_bytes"], index.TotalBytes());
  EXPECT_EQ(json["largest_checkpoint_bytes"], index.largest_bytes);
  EXPECT_EQ(json["zstd_checkpoints"], index.compressed_checkpoints);
  EXPECT_EQ(json["zstd_from_bytes"], index.compressed_from_bytes);
  EXPECT_EQ(json["zstd_bytes"], index.compressed_bytes);
  EXPECT_EQ(json["movable_checkpoints"], index.movable_checkpoints);
  EXPECT_EQ(json["moved_index_bytes"], index.moved_total_bytes);
  // None of them stands for another by chance.
  EXPECT_GT(index.movable_checkpoints, 0);
  EXPECT_LT(index.moved_total_bytes, index.TotalBytes());
  EXPECT_LT(index.compressed_bytes, index.compressed_from_bytes);
}

TEST(SurveyArchiveTest, CountsTheSectorsOfAnImageOfACd) {
  ASSERT_OK_AND_ASSIGN(Surveyed silence, Survey("silence.7z"));
  const Json &image = silence.blocks[0]["members"][0]["cd_image"];
  EXPECT_EQ(image["stride"], 2352);
  EXPECT_EQ(image["sectors"], 3);
  EXPECT_EQ(image["silent_sectors"], 3);
  EXPECT_EQ(image["mode1"]["sectors"], 0);
}

TEST(SurveyArchiveTest, CountsTheArchivesItDidNotLookInto) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("nested.7z"));
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  Json block;
  ASSERT_THAT(
      SurveyArchive(file,
                    {.spacings = {100'000},
                     .spool = {.directory = ::testing::TempDir(),
                               .limit = uint64_t{1} << 30},
                     .memory = &memory,
                     .limits = {.listed = 10, .opened = 1, .blocks = 10},
                     .stop = &stop},
                    {.find_block = [](size_t) { return Json(); },
                     .on_block =
                         [&](size_t, const Json &record) {
                           block = record;
                           return absl::OkStatus();
                         }}),
      ::absl_testing::IsOk());
  EXPECT_EQ(block["unopened_members"], 1);
  EXPECT_FALSE(block["members"][1].contains("archive"));
}

TEST(CdImageJsonTest, HasEachCountUnderItsName) {
  CdImageCounts counts;
  counts.stride = 1;
  counts.sectors = 2;
  counts.trailing_bytes = 3;
  counts.audio_sectors = 4;
  counts.silent_sectors = 5;
  counts.big_endian_sectors = 6;
  counts.flac_bytes = 7;
  counts.mode0_sectors = 8;
  counts.mode0_not_zero = 9;
  counts.mode1 = {.sectors = 10,
                  .exact = 11,
                  .wrong_edc = 12,
                  .wrong_ecc = 13,
                  .wrong_edc_and_ecc = 14,
                  .wrong_zeros = 15};
  counts.form1.sectors = 16;
  counts.form2_sectors = 17;
  counts.form2_exact = 18;
  counts.form2_zero_edc = 19;
  counts.form2_wrong_edc = 20;
  counts.formless_sectors = 21;
  counts.unknown_mode_sectors = 22;
  counts.addresses_in_place = 23;
  counts.addresses_elsewhere = 24;
  counts.addresses_not_bcd = 25;
  counts.address_jumps = 26;
  counts.empty_subchannels = 27;
  EXPECT_EQ(
      CdImageJson(counts).dump(),
      R"({"stride":1,"sectors":2,"trailing_bytes":3,"audio_sectors":4,)"
      R"("silent_sectors":5,"big_endian_sectors":6,"flac_bytes":7,)"
      R"("mode0_sectors":8,"mode0_not_zero":9,"mode1":{"sectors":10,)"
      R"("exact":11,"wrong_edc":12,"wrong_ecc":13,"wrong_edc_and_ecc":14,)"
      R"("wrong_zeros":15},"form1":{"sectors":16,"exact":0,"wrong_edc":0,)"
      R"("wrong_ecc":0,"wrong_edc_and_ecc":0,"wrong_zeros":0},)"
      R"("form2_sectors":17,"form2_exact":18,"form2_zero_edc":19,)"
      R"("form2_wrong_edc":20,"formless_sectors":21,)"
      R"("unknown_mode_sectors":22,"addresses_in_place":23,)"
      R"("addresses_elsewhere":24,"addresses_not_bcd":25,)"
      R"("address_jumps":26,"empty_subchannels":27})");
}

TEST(SurveyArchiveTest, SharesTheAllowanceWithTheArchivesInside) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("nested.7z"));
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  // copy.7z and separate.7z are opened. Of what is left, text.txt is listed,
  // and then the one member of copy.7z. Of the three blocks inside, two are
  // measured.
  MemberAllowance limits = {.listed = 2, .opened = 2, .blocks = 2};
  Json block;
  ASSERT_THAT(SurveyArchive(file,
                            {.spacings = {100'000},
                             .spool = {.directory = ::testing::TempDir(),
                                       .limit = uint64_t{1} << 30},
                             .memory = &memory,
                             .limits = limits,
                             .stop = &stop},
                            {.find_block = [](size_t) { return Json(); },
                             .on_block =
                                 [&](size_t, const Json &record) {
                                   block = record;
                                   return absl::OkStatus();
                                 }}),
              ::absl_testing::IsOk());
  ASSERT_THAT(block["members"], SizeIs(3));
  EXPECT_THAT(block["members"][0]["archive"]["block_records"][0]["members"],
              SizeIs(1));
  const Json &separate = block["members"][1]["archive"]["block_records"];
  EXPECT_EQ(block["members"][1]["archive"]["unmeasured_blocks"], 1);
  ASSERT_THAT(separate, SizeIs(1));
  EXPECT_THAT(separate[0]["members"], SizeIs(0));
  EXPECT_THAT(separate[0]["more_members"], SizeIs(1));
}

TEST(SurveyArchiveTest, GoesNoDeeperThanEightArchives) {
  ASSERT_OK_AND_ASSIGN(Surveyed deep, Survey("deep.7z"));
  Json archive = {{"block_records", deep.blocks}};
  int depth = 0;
  while (archive.contains("block_records")) {
    Json inner = archive["block_records"][0]["members"][0]["archive"];
    archive = std::move(inner);
    ++depth;
  }
  EXPECT_EQ(depth, 9);
  EXPECT_EQ(archive["reason"], "too deep");
}

TEST(SurveyArchiveTest, SaysWhyABlockWasNotMeasured) {
  ASSERT_OK_AND_ASSIGN(Surveyed encrypted, Survey("encrypted.7z"));
  EXPECT_EQ(encrypted.archive["encrypted"], true);
  EXPECT_FALSE(encrypted.archive.contains("reason"));
  EXPECT_FALSE(encrypted.archive.contains("content_id"));
  EXPECT_EQ(encrypted.blocks[0]["reason"], "encrypted");
  EXPECT_FALSE(encrypted.blocks[0].contains("retry"));
  ASSERT_OK_AND_ASSIGN(Surveyed bzip2, Survey("bzip2.7z"));
  EXPECT_EQ(bzip2.blocks[0]["reason"], "unsupported");
  EXPECT_EQ(bzip2.blocks[0]["method"], "BZip2");
}

TEST(SurveyArchiveTest, SaysWhyAnArchiveWasNotMeasured) {
  ASSERT_OK_AND_ASSIGN(Surveyed header, Survey("encrypted_header.7z"));
  EXPECT_EQ(header.archive["reason"], "encrypted header");
  ASSERT_OK_AND_ASSIGN(Surveyed text, Survey("text.txt"));
  EXPECT_EQ(text.archive["reason"], "not a 7z, zip, rar or tar archive");
}

TEST(SurveyArchiveTest, KnowsAFirstVolumeFromADamagedArchive) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  ASSERT_OK_AND_ASSIGN(std::string whole,
                       bedrock::ReadFileToString(TestFilePath("lzma.7z")));
  auto survey = [&](std::string_view bytes) -> absl::StatusOr<Surveyed> {
    std::string path = absl::StrCat(directory, "/a.7z");
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, path, O_RDONLY));
    return Survey(file);
  };
  ASSERT_OK_AND_ASSIGN(Surveyed cut, survey(std::string_view(whole).substr(
                                         0, whole.size() / 2)));
  EXPECT_EQ(cut.archive["reason"], "cut or multi-volume");
  std::string damaged = whole;
  damaged[damaged.size() - 2] ^= 1;
  ASSERT_OK_AND_ASSIGN(Surveyed bad_header, survey(damaged));
  EXPECT_EQ(bad_header.archive["reason"], "damaged");
  damaged = whole;
  damaged[whole.size() / 2] ^= 1;
  ASSERT_OK_AND_ASSIGN(Surveyed bad_block, survey(damaged));
  EXPECT_EQ(bad_block.blocks[0]["reason"], "damaged");
}

TEST(SurveyArchiveTest, WhatAnotherRunMayManageIsMarked) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("nested.7z"));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(file, /*memory_limit=*/1));
  EXPECT_EQ(surveyed.blocks[0]["reason"], "memory");
  EXPECT_EQ(surveyed.blocks[0]["retry"], true);
  EXPECT_EQ(surveyed.archive["retry"], true);
  // The block is measured, and an archive in it is not.
  ASSERT_OK_AND_ASSIGN(surveyed, Survey(file, uint64_t{1} << 30,
                                        /*spool_limit=*/1));
  EXPECT_EQ(surveyed.blocks[0]["members"][0]["archive"]["reason"],
            "too large to copy");
  EXPECT_FALSE(surveyed.blocks[0].contains("retry"));
  // One that could not be copied for another reason may be the next time.
  ASSERT_OK_AND_ASSIGN(surveyed, Survey(file, uint64_t{1} << 30,
                                        uint64_t{1} << 30, "/nonexistent"));
  EXPECT_EQ(surveyed.blocks[0]["members"][0]["archive"]["reason"],
            "input or output");
  EXPECT_EQ(surveyed.blocks[0]["retry"], true);
  EXPECT_EQ(surveyed.archive["retry"], true);
}

TEST(SurveyArchiveTest, UsesTheRecordsOfAnEarlierRun) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenTestFile("separate.7z"));
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey(file));
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {.spacings = {100'000},
                            .spool = {.directory = "/", .limit = 0},
                            .memory = &memory,
                            .stop = &stop};
  std::vector<size_t> measured;
  auto find = [&](size_t block) {
    return block == 0 ? whole.blocks[0] : Json();
  };
  ASSERT_OK_AND_ASSIGN(
      Json archive, SurveyArchive(file, options,
                                  {.find_block = find,
                                   .on_block = [&](size_t block, const Json &) {
                                     measured.push_back(block);
                                     return absl::OkStatus();
                                   }}));
  EXPECT_THAT(measured, ::testing::ElementsAre(1));
  EXPECT_EQ(archive, whole.archive);
  // A signal, and a record that cannot be kept, end it.
  EXPECT_THAT(SurveyArchive(file, options,
                            {.find_block = find,
                             .on_block =
                                 [](size_t, const Json &) {
                                   return absl::DataLossError("full");
                                 }}),
              StatusIs(absl::StatusCode::kDataLoss));
  stop.Set();
  EXPECT_THAT(
      SurveyArchive(
          file, options,
          {.find_block = find,
           .on_block = [](size_t, const Json &) { return absl::OkStatus(); }}),
      StatusIs(absl::StatusCode::kCancelled));
}

}  // namespace
}  // namespace refold
