// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Rar and tar archives, by themselves and inside others.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/hash.h"
#include "refold/measure.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/survey.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/fake_tar.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Ge;
using ::testing::SizeIs;

struct Surveyed {
  Json archive;
  std::vector<Json> blocks;
};

struct Limits {
  MemberAllowance members = {};
  uint64_t spool = uint64_t{1} << 30;
  uint64_t memory = uint64_t{1} << 30;
};

// Does not measure the blocks that are in `known`.
absl::StatusOr<Surveyed> Survey(const std::vector<std::string> &files,
                                const Limits &limits = {},
                                const std::vector<Json> &known = {}) {
  std::vector<bedrock::FileDescriptor> opened;
  for (const std::string &bytes : files) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     OpenBytes(bytes, ::testing::TempDir()));
    opened.push_back(std::move(file));
  }
  std::vector<const bedrock::FileDescriptor *> volumes;
  for (const bedrock::FileDescriptor &file : opened) volumes.push_back(&file);
  MemoryBudget memory(limits.memory);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {
      .spacings = {100'000},
      .spool = {.directory = ::testing::TempDir(), .limit = limits.spool},
      .memory = &memory,
      .limits = limits.members,
      .stop = &stop};
  Surveyed surveyed;
  ASSIGN_OR_RETURN(
      surveyed.archive,
      SurveyVolumes(volumes, options,
                    {.find_block =
                         [&](size_t block) {
                           return block < known.size() ? known[block] : Json();
                         },
                     .on_block =
                         [&](size_t, const Json &record) {
                           surveyed.blocks.push_back(record);
                           return absl::OkStatus();
                         }}));
  return surveyed;
}

absl::StatusOr<std::string> TestFile(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

absl::StatusOr<std::vector<std::string>> SampleVolumes(std::string_view stem,
                                                       int count) {
  std::vector<std::string> files;
  for (int i = 1; i <= count; ++i) {
    ASSIGN_OR_RETURN(std::string bytes,
                     TestFile(absl::StrCat(stem, i, ".rar")));
    files.push_back(std::move(bytes));
  }
  return files;
}

std::string Blake3Of(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return hash.Hex();
}

// Both formats of rar.
class SurveyRarTest : public ::testing::TestWithParam<int> {};
INSTANTIATE_TEST_SUITE_P(Formats, SurveyRarTest, ::testing::Values(4, 5));

TEST_P(SurveyRarTest, DescribesAnArchiveAndItsMembers) {
  std::string text(300'000, 'a');
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "directory", .directory = true},
                             {.name = "directory/empty"},
                             {.name = "text.txt", .contents = text},
                             {.name = "silence.bin",
                              .contents = std::string(3 * 2352, '\0')}},
                 .recovery_record = true};
  std::string bytes = rar.Bytes();
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  const Json &archive = surveyed.archive;
  EXPECT_EQ(archive["format"], "rar");
  EXPECT_EQ(archive["version"], GetParam());
  EXPECT_EQ(archive["volumes"], 1);
  EXPECT_EQ(archive["recovery_record"], true);
  EXPECT_EQ(archive["locked"], false);
  EXPECT_EQ(archive["solid"], false);
  EXPECT_EQ(archive["encrypted"], false);
  EXPECT_EQ(archive["files"], 4);
  EXPECT_EQ(archive["directories"], 1);
  EXPECT_EQ(archive["empty_files"], 1);
  EXPECT_EQ(archive["header_bytes"], bytes.size() - 300'000 - 7056);
  EXPECT_EQ(archive["content_id"].get<std::string>().size(), 64);

  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["method"], absl::StrCat("RAR ", GetParam()));
  EXPECT_FALSE(block.contains("reason")) << block;
  EXPECT_EQ(block["member_count"], 2);
  EXPECT_EQ(block["packed"], 307'056);
  EXPECT_EQ(block["unpacked"], 307'056);
  EXPECT_EQ(block["checked"], 307'056);
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(bytes)}));
  ASSERT_THAT(block["coders"], SizeIs(1));
  EXPECT_EQ(block["coders"][0]["method"],
            absl::StrCat("RAR ", GetParam(), " stored"));
  EXPECT_EQ(block["coders"][0]["members"], 2);
  ASSERT_THAT(block["members"], SizeIs(2));
  EXPECT_EQ(block["members"][0]["blake3"], Blake3Of(text));
  EXPECT_EQ(block["members"][0]["type"], "text");
  EXPECT_EQ(block["members"][1]["cd_image"]["silent_sectors"], 3);
}

TEST_P(SurveyRarTest, UnpacksVolumesGivenInAnyOrder) {
  std::string text(2'500, 'a');
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = text},
                             {.name = "b", .contents = "bbb"}}};
  std::vector<std::string> files = rar.Volumes(1'000);
  ASSERT_THAT(files, SizeIs(3));
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey(files));
  ASSERT_THAT(whole.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(whole.archive["volumes"], 3);
  const Json &block = whole.blocks[0];
  EXPECT_EQ(block["checked"], 2'503) << block;
  EXPECT_EQ(block["packed_blake3"],
            Json({Blake3Of(files[0]), Blake3Of(files[1]), Blake3Of(files[2])}));
  std::ranges::reverse(files);
  ASSERT_OK_AND_ASSIGN(Surveyed reversed, Survey(files));
  EXPECT_EQ(reversed.archive["content_id"], whole.archive["content_id"]);
  // Any of them alone says why it is not unpacked.
  for (const std::string &file : files) {
    ASSERT_OK_AND_ASSIGN(Surveyed alone, Survey({file}));
    EXPECT_EQ(alone.archive["reason"], "other volumes not given");
    EXPECT_EQ(alone.archive["first_volume"], &file == &files.back());
    EXPECT_THAT(alone.blocks, SizeIs(0));
  }
  ASSERT_OK_AND_ASSIGN(Surveyed gap, Survey({files[0], files[2]}));
  EXPECT_EQ(gap.archive["reason"], "other volumes not given");
}

TEST_P(SurveyRarTest, GoesOnBehindAVolumeThatEndsWithAMember) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = std::string(1'000, 'a')},
                             {.name = "b", .contents = std::string(2'000, 'b')},
                             {.name = "c", .contents = "c"}}};
  std::vector<std::string> files = rar.Volumes(1'000);
  ASSERT_THAT(files, SizeIs(4));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["checked"], 3'001) << block;
  EXPECT_EQ(block["member_count"], 3);
  EXPECT_THAT(block["packed_blake3"], SizeIs(4));
  EXPECT_TRUE(surveyed.archive.contains("content_id"));
}

TEST_P(SurveyRarTest, AnEncryptedMemberInTwoVolumesDoesNotHideTheNext) {
  FakeRar rar = {
      .format = GetParam(),
      .members = {
          {.name = "a", .contents = "a"},
          {.name = "b", .contents = std::string(1'500, 'b'), .encrypted = true},
          {.name = "c", .contents = "c"},
          {.name = "d", .contents = "d"}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(rar.Volumes(1'000)));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["member_count"], 3) << block;
  EXPECT_EQ(block["failed_members"], Json({{"encrypted", 1}}));
}

TEST_P(SurveyRarTest, MeasuresAMemberOfAnUnknownKindOfFile) {
  FakeRar rar = {
      .format = GetParam(),
      .members = {{.name = "a", .contents = "a", .attributes = 1},
                  // It has contents, but claims to be a directory.
                  {.name = "b", .contents = "b", .attributes = 0040755}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 2) << surveyed.blocks[0];
}

TEST(SurveyStreamTest, DoesNotTakeLibarchivesWordForTheEnd) {
  // It passes over what goes on from nowhere.
  FakeRar rar = {.members = {{.name = "a", .contents = "a"},
                             {.name = "b", .contents = "b", .continues = true},
                             {.name = "c", .contents = "c"}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["reason"], "damaged") << block;
  EXPECT_THAT(block["detail"].get<std::string>(),
              ::testing::HasSubstr("too early"));
  EXPECT_EQ(block["member_count"], 1);
  EXPECT_EQ(block["failed_members"],
            Json({{"damaged", 1}, {"not reached", 1}}));
}

TEST_P(SurveyRarTest, AMemberThatEndsEarlyIsDamaged) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = "aaa", .size = 5}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 0) << surveyed.blocks[0];
  EXPECT_EQ(surveyed.blocks[0]["failed_members"], Json({{"damaged", 1}}));
}

TEST(SurveyStreamTest, UnpacksWhatWinRarCompressed) {
  struct Sample {
    std::string_view name;
    uint64_t members;
    uint64_t unpacked;
  };
  for (const Sample &sample :
       {Sample{"test_read_format_rar_compress_best.rar", 3, 40'242},
        Sample{"test_read_format_rar_ppmd_lzss_conversion.rar", 1, 241'647'978},
        Sample{"test_read_format_rar5_compressed.rar", 1, 1'200},
        Sample{"test_read_format_rar5_multiple_files_solid.rar", 4, 16'384}}) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, TestFile(sample.name));
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
    ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
    const Json &block = surveyed.blocks[0];
    EXPECT_FALSE(block.contains("failed_members")) << block;
    EXPECT_EQ(block["member_count"], sample.members) << sample.name;
    // It has each member's CRC-32, and all of them matched.
    EXPECT_EQ(block["checked"], sample.unpacked) << sample.name;
    EXPECT_GT(block["decoder_memory"], 0);
  }
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> volumes,
      SampleVolumes("test_read_format_rar5_multiarchive_solid.part0", 4));
  ASSERT_OK_AND_ASSIGN(Surveyed solid, Survey(volumes));
  ASSERT_THAT(solid.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(solid.archive["solid"], true);
  EXPECT_EQ(solid.blocks[0]["member_count"], 9);
  EXPECT_EQ(solid.blocks[0]["checked"], solid.blocks[0]["unpacked"]);
}

TEST(SurveyStreamTest, ReadsNothingOfWhatLibarchiveCannotUnpack) {
  struct Case {
    FakeRar rar;
    std::string_view reason;
  };
  FakeRarMember first = {.name = "a", .contents = "aaa"};
  FakeRarMember solid = {
      .name = "b", .contents = "bbb", .method = 3, .solid = true};
  FakeRarMember version7 = {
      .name = "b", .contents = "bbb", .method = 3, .version = 70};
  FakeRarMember large = {
      .name = "b", .contents = "bbb", .method = 3, .dictionary_bits = 10};
  FakeRarMember unknown = {
      .name = "b", .contents = "bbb", .unknown_size = true};
  for (const Case &one :
       {Case{{.format = 4, .members = {first, solid}, .solid = true},
             "solid RAR 4"},
        Case{{.members = {first, first}, .metadata = true},
             "RAR archive metadata"},
        Case{{.members = {first, unknown}}, "RAR member of unknown size"},
        Case{{.members = {first, version7}}, "RAR 7"},
        Case{{.members = {first, large}}, "RAR dictionary over 64 MiB"}}) {
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({one.rar.Bytes()}));
    ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
    const Json &block = surveyed.blocks[0];
    EXPECT_EQ(block["reason"], one.reason);
    EXPECT_THAT(block["coders"], SizeIs(Ge(1)));
    EXPECT_FALSE(block.contains("packed_blake3"));
    EXPECT_EQ(surveyed.archive["files"], 2);
  }
}

TEST_P(SurveyRarTest, GoesOnAfterAMemberThatItCannotUnpack) {
  FakeRarMember encrypted = {.name = "encrypted",
                             .contents = std::string(5'000, 'x'),
                             .method = 3,
                             .encrypted = true};
  FakeRarMember last = {.name = "last", .contents = "last"};
  FakeRar rar = {
      .format = GetParam(),
      .members = {{.name = "first", .contents = "first"}, encrypted, last}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(surveyed.archive["encrypted"], true);
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(block.contains("reason")) << block;
  EXPECT_EQ(block["failed_members"], Json({{"encrypted", 1}}));
  EXPECT_THAT(block["members"], SizeIs(2));
  EXPECT_TRUE(surveyed.archive.contains("content_id"));
}

TEST(SurveyStreamTest, DoesNotTakeAnOldMethodForANewOne) {
  FakeRar rar = {.format = 4,
                 .members = {{.name = "old",
                              .contents = std::string(5'000, 'x'),
                              .method = 3,
                              .version = 20},
                             {.name = "last", .contents = "last"}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(surveyed.blocks[0]["failed_members"], Json({{"unsupported", 1}}));
  EXPECT_THAT(surveyed.blocks[0]["members"], SizeIs(1));
}

TEST_P(SurveyRarTest, CountsWhatIsBehindTheDamage) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "first", .contents = "first"},
                             // It is not compressed as its header says.
                             {.name = "damaged",
                              .contents = std::string(5'000, '\xFF'),
                              .method = 3},
                             {.name = "wrong", .contents = "x", .crc32 = 1},
                             {.name = "last", .contents = "last"}}};
  std::string bytes = rar.Bytes();
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["members"][0]["blake3"], Blake3Of("first")) << block;
  uint64_t failed = 0;
  for (const Json &count : block["failed_members"]) {
    failed += count.get<uint64_t>();
  }
  EXPECT_EQ(block["member_count"].get<uint64_t>() + failed, 4) << block;
  EXPECT_GE(NumberIn(block["failed_members"], "damaged"), 1) << block;
  // The files are read to their ends all the same.
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(bytes)}));
}

TEST(SurveyStreamTest, DescribesATarArchive) {
  std::vector<FakeTarMember> members = {
      {.name = "directory/", .type = '5'},
      {.name = "text.txt", .contents = std::string(300'000, 'a')},
      {.name = "text.txt", .contents = "twice"},
      {.name = "link", .type = '2'},
      {.name = "empty"}};
  std::string bytes = FakeTar(members);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &archive = surveyed.archive;
  EXPECT_EQ(archive["format"], "tar");
  EXPECT_EQ(archive["files"], 5);
  EXPECT_EQ(archive["directories"], 1);
  EXPECT_EQ(archive["empty_files"], 1);
  EXPECT_EQ(archive["duplicate_names"], 1);
  EXPECT_EQ(archive["with_modification_time"], 5);
  EXPECT_EQ(archive["header_bytes"], bytes.size() - 300'005);
  EXPECT_TRUE(archive.contains("content_id"));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["method"], "tar");
  EXPECT_EQ(block["links"], 1);
  EXPECT_EQ(block["checked"], 0);
  ASSERT_THAT(block["members"], SizeIs(2));
  EXPECT_EQ(block["members"][1]["blake3"], Blake3Of("twice"));
  // What the block says is enough for the archive's record.
  ASSERT_OK_AND_ASSIGN(Surveyed again, Survey({bytes}, {}, surveyed.blocks));
  EXPECT_THAT(again.blocks, SizeIs(0));
  EXPECT_EQ(again.archive, archive);
}

TEST(SurveyStreamTest, SaysThatATarArchiveIsCut) {
  std::vector<FakeTarMember> members = {
      {.name = "a", .contents = "a"},
      {.name = "b", .contents = std::string(5'000, 'b')}};
  std::string bytes = FakeTar(members);
  bytes.resize(3'000);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(surveyed.blocks[0]["reason"], "damaged");
  EXPECT_THAT(surveyed.blocks[0]["members"], SizeIs(1));
}

TEST(SurveyStreamTest, HasALimitForTheHolesOfSparseFiles) {
  std::vector<FakeTarMember> members = {
      {.name = "days", .contents = "a", .sparse_size = uint64_t{1} << 50},
      {.name = "short", .contents = "b", .sparse_size = 1'000'000},
      {.name = "none", .contents = "c"}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({FakeTar(members)}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["failed_members"], Json({{"sparse and too large", 1}}))
      << block;
  EXPECT_EQ(block["unpacked"], 1'000'001);
}

TEST(SurveyStreamTest, OnlyHolesAreTakenFromTheAllowance) {
  std::vector<FakeTarMember> members = {
      {.name = "a", .contents = std::string(5'000, 'a')},
      {.name = "b", .contents = std::string(5'000, 'b')}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({FakeTar(members)}, {.members = {.bytes = 100}}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 2) << surveyed.blocks[0];
}

TEST(SurveyStreamTest, SaysThatMoreIsBehindTheEndOfATarArchive) {
  std::vector<FakeTarMember> members = {
      {.name = "a", .contents = std::string(2'000'000, 'a')}};
  std::string bytes = FakeTar(members);
  ASSERT_OK_AND_ASSIGN(Surveyed alone, Survey({bytes + std::string(9'000, 0)}));
  ASSERT_THAT(alone.blocks, SizeIs(1));
  EXPECT_FALSE(alone.blocks[0].contains("bytes_after_end"));
  ASSERT_OK_AND_ASSIGN(Surveyed two, Survey({bytes + bytes}));
  ASSERT_THAT(two.blocks, SizeIs(1));
  EXPECT_GT(two.blocks[0]["bytes_after_end"], 2'000'000);
  EXPECT_LT(two.blocks[0]["bytes_after_end"], 2'000'200);
}

TEST(SurveyStreamTest, LooksIntoArchivesInsideOthers) {
  std::vector<FakeTarMember> tar = {{.name = "text", .contents = "in a tar"}};
  FakeRar rar = {.members = {{.name = "a.tar", .contents = FakeTar(tar)}}};
  FakeZip zip = {.members = {{.name = "a.rar", .contents = rar.Bytes()}}};
  std::vector<FakeTarMember> outer = {
      {.name = "a.zip", .contents = zip.Bytes()}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({FakeTar(outer)}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &in_tar = surveyed.blocks[0]["members"][0]["archive"];
  EXPECT_EQ(in_tar["format"], "zip") << surveyed.blocks[0];
  const Json &in_zip =
      in_tar["block_records"][0]["streams"][0]["members"][0]["archive"];
  EXPECT_EQ(in_zip["format"], "rar");
  const Json &in_rar = in_zip["block_records"][0]["members"][0]["archive"];
  EXPECT_EQ(in_rar["format"], "tar");
  EXPECT_EQ(in_rar["block_records"][0]["members"][0]["blake3"],
            Blake3Of("in a tar"));
}

// The volumes of two archives, one of them named in the old way.
std::vector<FakeZipMember> ZippedVolumes(int format) {
  std::string text(2'500, 'a');
  FakeRar one = {.format = format,
                 .members = {{.name = "a", .contents = text}}};
  FakeRar two = {.format = format,
                 .members = {{.name = "b", .contents = text + "b"}}};
  std::vector<std::string> parts = one.Volumes(1'000);
  std::vector<std::string> old_parts = two.Volumes(1'000);
  return {{.name = "one.part1.rar", .contents = parts[0]},
          {.name = "one.part2.rar", .contents = parts[1]},
          {.name = "one.part3.rar", .contents = parts[2]},
          {.name = "two.r00", .contents = old_parts[1]},
          {.name = "two.r01", .contents = old_parts[2]},
          {.name = "two.RAR", .contents = old_parts[0]}};
}

TEST_P(SurveyRarTest, JoinsVolumesInsideAnArchive) {
  std::vector<FakeZipMember> zipped = ZippedVolumes(GetParam());
  std::vector<FakeTarMember> tarred;
  for (const FakeZipMember &member : zipped) {
    tarred.push_back({.name = member.name, .contents = member.contents});
  }
  FakeZip zip = {.members = zipped};
  for (const std::string &bytes : {zip.Bytes(), FakeTar(tarred)}) {
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
    ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
    const Json &sets = surveyed.blocks[0]["volume_sets"];
    ASSERT_THAT(sets, SizeIs(2)) << surveyed.blocks[0];
    uint64_t unpacked = 0;
    for (const Json &set : sets) {
      EXPECT_EQ(set["volumes"], 3) << set;
      EXPECT_EQ(set["block_records"][0]["checked"],
                set["block_records"][0]["unpacked"]);
      unpacked += NumberIn(set["block_records"][0], "checked");
    }
    EXPECT_EQ(unpacked, 5'001);
  }
}

TEST(SurveyStreamTest, JoinsVolumesInsideABlockOf7z) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, TestFile("rar_volumes.7z"));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["members"][0]["in_volume_set"], true);
  ASSERT_THAT(block["volume_sets"], SizeIs(2));
  uint64_t members = 0;
  for (const Json &set : block["volume_sets"]) {
    EXPECT_FALSE(Has(set, "reason")) << set;
    members += NumberIn(set["block_records"][0], "member_count");
  }
  EXPECT_EQ(members, 2 + 9);
}

TEST(SurveyStreamTest, JoinsVolumesInSeveralBlocksOf7z) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, TestFile("rar_volumes_apart.7z"));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(4));
  EXPECT_FALSE(surveyed.blocks[3].contains("volume_sets"));
  ASSERT_THAT(surveyed.archive["volume_sets"], SizeIs(1));
  const Json &set = surveyed.archive["volume_sets"][0];
  EXPECT_FALSE(Has(set, "reason")) << set;
  EXPECT_EQ(set["block_records"][0]["member_count"], 9);
  // A run that goes on has to read them all again.
  std::vector<Json> known(surveyed.blocks.begin(), surveyed.blocks.begin() + 2);
  ASSERT_OK_AND_ASSIGN(Surveyed again, Survey({bytes}, {}, known));
  EXPECT_THAT(again.blocks, SizeIs(4));
  EXPECT_FALSE(Has(again.archive["volume_sets"][0], "reason"));
}

TEST(SurveyStreamTest, ASetIsUnpackedAsSoonAsItIsWhole) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, TestFile("rar_sets_apart.7z"));
  // Enough for the last archive alone, but not for a set besides it.
  ASSERT_OK_AND_ASSIGN(Surveyed enough, Survey({bytes}, {.spool = 180'000}));
  ASSERT_THAT(enough.blocks, SizeIs(11));
  EXPECT_FALSE(Has(enough.blocks[10]["members"][0]["archive"], "reason"))
      << enough.blocks[10];
  ASSERT_THAT(enough.archive["volume_sets"], SizeIs(2));
  for (const Json &set : enough.archive["volume_sets"]) {
    EXPECT_FALSE(Has(set, "reason")) << set;
  }
  // They are held until then, and count.
  ASSERT_OK_AND_ASSIGN(Surveyed little, Survey({bytes}, {.spool = 20'000}));
  EXPECT_EQ(little.archive["volume_sets"][0]["reason"],
            "other volumes not given");
}

TEST(SurveyStreamTest, ASetIsTriedAgainIfItNeededMoreMemory) {
  ASSERT_OK_AND_ASSIGN(std::string packed, TestFile("ppmd.7z"));
  FakeRar rar = {.members = {{.name = "a.7z", .contents = packed}}};
  std::vector<FakeZipMember> zipped;
  for (const std::string &volume : rar.Volumes(packed.size() / 2 + 1)) {
    zipped.push_back({.name = absl::StrCat("a.part", zipped.size() + 1, ".rar"),
                      .contents = volume,
                      .level = {}});
  }
  FakeZip zip = {.members = zipped};
  ASSERT_OK_AND_ASSIGN(Surveyed small,
                       Survey({zip.Bytes()}, {.memory = 24'000'000}));
  ASSERT_THAT(small.blocks, SizeIs(1));
  // The volumes were unpacked, but not what they hold.
  ASSERT_TRUE(small.blocks[0].contains("volume_sets")) << small.blocks[0];
  EXPECT_THAT(small.blocks[0]["volume_sets"].dump(),
              ::testing::HasSubstr("\"memory\""));
  EXPECT_EQ(small.blocks[0]["retry"], true);
  EXPECT_EQ(small.archive["retry"], true);
  ASSERT_OK_AND_ASSIGN(Surveyed large, Survey({zip.Bytes()}));
  EXPECT_FALSE(Has(large.archive, "retry"));
}

TEST(SurveyStreamTest, KeepsNoMoreVolumesThanTheSpoolHolds) {
  FakeZip zip = {.members = ZippedVolumes(5)};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({zip.Bytes()}, {.spool = 4'000}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &group = surveyed.blocks[0];
  EXPECT_EQ(group["streams"][5]["members"][0]["archive"]["reason"],
            "too large to copy");
  std::vector<std::string> reasons;
  for (const Json &set : group["volume_sets"]) {
    reasons.push_back(set.value("reason", ""));
  }
  EXPECT_THAT(reasons,
              ::testing::UnorderedElementsAre("", "other volumes not given"));
}

TEST(SurveyStreamTest, AGroupOfAZipArchiveHoldsAllVolumes) {
  FakeRar rar = {.members = {{.name = "a", .contents = std::string(30, 'a')}}};
  std::vector<std::string> volumes = rar.Volumes(10);
  FakeZip zip;
  for (int i = 0; i < 998; ++i) {
    zip.members.push_back({.name = absl::StrCat(i), .contents = "x"});
  }
  for (size_t i = 0; i < volumes.size(); ++i) {
    zip.members.push_back({.name = absl::StrCat("a.part", i + 1, ".rar"),
                           .contents = volumes[i]});
    // Another file between them does not part them.
    if (i == 0) zip.members.push_back({.name = "a.txt", .contents = "x"});
  }
  zip.members.push_back({.name = "z", .contents = "x"});
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({zip.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(2));
  EXPECT_THAT(surveyed.blocks[0]["streams"], SizeIs(1'002));
  EXPECT_EQ(surveyed.blocks[0]["volume_sets"][0]["volumes"], 3);

  // Records of groups that an earlier version divided otherwise are of no use.
  std::vector<Json> known = surveyed.blocks;
  known[0]["streams"].erase(1'001);
  ASSERT_OK_AND_ASSIGN(Surveyed again, Survey({zip.Bytes()}, {}, known));
  EXPECT_THAT(again.blocks, SizeIs(2));
  EXPECT_EQ(again.archive["content_id"], surveyed.archive["content_id"]);
}

TEST(SurveyStreamTest, TakesArchivesInsideFromTheAllowance) {
  FakeRar rar = {.members = {{.name = "a", .contents = std::string(900, 'a')}}};
  FakeZip zip = {.members = {{.name = "a.rar", .contents = rar.Bytes()},
                             {.name = "b.rar", .contents = rar.Bytes()}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({zip.Bytes()}, {.members = {.bytes = 1'000}}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &streams = surveyed.blocks[0]["streams"];
  EXPECT_THAT(streams[0]["members"][0]["archive"]["block_records"], SizeIs(1));
  const Json &second = streams[1]["members"][0]["archive"];
  EXPECT_EQ(second["unmeasured_blocks"], 1);
  EXPECT_THAT(second["block_records"], SizeIs(0));
}

TEST(SurveyStreamTest, TellsOtherFilesFromArchives) {
  ASSERT_OK_AND_ASSIGN(Surveyed text, Survey({"no archive at all"}));
  EXPECT_EQ(text.archive["reason"], "not a 7z, zip, rar or tar archive");
  ASSERT_OK_AND_ASSIGN(Surveyed split, Survey({"PK\x03\x04", "more"}));
  EXPECT_EQ(split.archive["reason"], "unsupported");
  FakeRar locked = {.encrypted_headers = true};
  ASSERT_OK_AND_ASSIGN(Surveyed encrypted, Survey({locked.Bytes()}));
  EXPECT_EQ(encrypted.archive["reason"], "encrypted header");
}

}  // namespace
}  // namespace refold
