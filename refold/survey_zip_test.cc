// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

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
#include "refold/measure.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/survey.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Pair;
using ::testing::SizeIs;

struct Surveyed {
  Json archive;
  std::vector<Json> blocks;
};

// Does not measure the blocks that are in `known` and not null.
absl::StatusOr<Surveyed> Survey(const bedrock::FileDescriptor &file,
                                const std::vector<Json> &known = {},
                                uint64_t memory_limit = uint64_t{1} << 30,
                                MemberAllowance limits = {}) {
  MemoryBudget memory(memory_limit);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {
      .spacings = {100'000},
      .spool = {.directory = ::testing::TempDir(), .limit = uint64_t{1} << 30},
      .memory = &memory,
      .limits = limits,
      .stop = &stop};
  Surveyed surveyed;
  ASSIGN_OR_RETURN(
      surveyed.archive,
      SurveyArchive(file, options,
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

absl::StatusOr<Surveyed> SurveyBytes(std::string_view bytes) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes(bytes, ::testing::TempDir()));
  return Survey(file);
}

absl::StatusOr<Surveyed> SurveyFile(std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  return Survey(file);
}

absl::StatusOr<std::string> TestFile(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

TEST(SurveyZipTest, DescribesAnArchiveAndItsMembers) {
  ASSERT_OK_AND_ASSIGN(std::string text, TestFile("text.txt"));
  std::vector<ZippedFile> members = {
      {.name = "directory/"},
      {.name = "text.txt", .contents = text},
      {.name = "silence.bin", .contents = std::string(3 * 2352, '\0')}};
  std::string bytes = Zip(members, ZipProgram::kTorrentZip);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, SurveyBytes(bytes));
  const Json &archive = surveyed.archive;
  EXPECT_EQ(archive["format"], "zip");
  EXPECT_EQ(archive["blocks"], 1);
  EXPECT_EQ(archive["files"], 3);
  EXPECT_EQ(archive["encrypted"], false);
  EXPECT_EQ(archive["mark"], "TorrentZip");
  EXPECT_EQ(archive["comment_bytes"], 22);
  EXPECT_EQ(archive["content_id"].get<std::string>().size(), 64);

  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &group = surveyed.blocks[0];
  EXPECT_EQ(group["empty_streams"], 1);
  ASSERT_THAT(group["streams"], SizeIs(2));
  // It sorts them by name.
  const Json &one = group["streams"][1];
  EXPECT_EQ(one["method"], "Deflate");
  EXPECT_EQ(one["unpacked"], 600'000);
  EXPECT_EQ(one["checked"], 600'000);
  EXPECT_EQ(one["spacings"][0]["checkpoints"], 5);
  EXPECT_GT(one["spacings"][0]["needed_bytes"], 1000);
  EXPECT_EQ(one["zip"]["method"], 8);
  EXPECT_EQ(one["zip"]["local_header_matches"], true);
  EXPECT_EQ(one["zlib"]["complete"], true);
  EXPECT_EQ(one["zlib"]["longest_prefix"], one["packed"]);
  EXPECT_THAT(one["zlib"]["settings"],
              ::testing::Contains(Json({{"level", 9}, {"memory", 8}})));
  const Json &two = group["streams"][0];
  EXPECT_EQ(two["members"][0]["cd_image"]["silent_sectors"], 3);
  // All but the packed streams.
  EXPECT_EQ(archive["header_bytes"],
            bytes.size() - one["packed"].get<uint64_t>() -
                two["packed"].get<uint64_t>() - ZlibDeflate("", 9).size());
}

TEST(SurveyZipTest, MeasuresTheOtherMethods) {
  ASSERT_OK_AND_ASSIGN(Surveyed deflate64, SurveyFile("deflate64.zip"));
  const Json &one = deflate64.blocks[0]["streams"][0];
  EXPECT_EQ(one["method"], "Deflate64");
  EXPECT_EQ(one["checked"], 600'000);
  EXPECT_EQ(one["spacings"][0]["checkpoints"], 5);
  EXPECT_EQ(one["spacings"][0]["full_window_bytes"], 5 * 65'536);
  EXPECT_FALSE(one.contains("zlib"));
  ASSERT_OK_AND_ASSIGN(Surveyed lzma, SurveyFile("lzma.zip"));
  EXPECT_EQ(lzma.blocks[0]["streams"][0]["checked"], 600'000);
}

TEST(SurveyZipTest, SaysWhyAMemberWasNotMeasured) {
  ASSERT_OK_AND_ASSIGN(Surveyed encrypted, SurveyFile("encrypted.zip"));
  EXPECT_EQ(encrypted.archive["encrypted"], true);
  EXPECT_EQ(encrypted.blocks[0]["streams"][0]["reason"], "encrypted");
  // Its packed bytes are read all the same.
  EXPECT_TRUE(encrypted.archive.contains("content_id"));
  ASSERT_OK_AND_ASSIGN(Surveyed bzip2, SurveyFile("bzip2.zip"));
  EXPECT_EQ(bzip2.blocks[0]["streams"][0]["reason"], "unsupported");
  EXPECT_EQ(bzip2.blocks[0]["streams"][0]["method"], "BZip2");

  // Made here, because no program writes these faults.
  FakeZip zip = {
      .members = {{.name = "a", .contents = "aaaa", .crc32 = 1},
                  {.name = "b", .contents = "bbbb"},
                  {.name = "c", .contents = "cccc", .offset = 1'000'000}}};
  ASSERT_OK_AND_ASSIGN(Surveyed damaged, SurveyBytes(zip.Bytes()));
  const Json &streams = damaged.blocks[0]["streams"];
  EXPECT_EQ(streams[0]["reason"], "damaged");
  EXPECT_EQ(streams[1]["checked"], 4);
  EXPECT_EQ(streams[2]["reason"], "damaged");
  EXPECT_FALSE(damaged.archive.contains("retry"));

  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenTestFile("deflate64.zip"));
  ASSERT_OK_AND_ASSIGN(Surveyed small, Survey(file, {}, /*memory_limit=*/1));
  EXPECT_EQ(small.blocks[0]["streams"][0]["reason"], "memory");
  EXPECT_EQ(small.blocks[0]["retry"], true);
  EXPECT_EQ(small.archive["retry"], true);
}

TEST(SurveyZipTest, KnowsAZipThatIsCutFromAnotherFile) {
  std::vector<ZippedFile> members = {
      {.name = "a", .contents = std::string(99, 'a')}};
  std::string bytes = Zip(members, ZipProgram::kInfoZip);
  ASSERT_OK_AND_ASSIGN(Surveyed cut,
                       SurveyBytes(std::string_view(bytes).substr(0, 40)));
  EXPECT_EQ(cut.archive["reason"], "cut or multi-volume");
  ASSERT_OK_AND_ASSIGN(Surveyed program,
                       SurveyBytes(absl::StrCat("MZ a program", bytes)));
  EXPECT_EQ(program.archive["format"], "zip");
}

// Every byte of the file, of a member or not, counts.
TEST(SurveyZipTest, TheContentIdDependsOnEveryByte) {
  // With what can stand behind a member, and a comment.
  std::vector<ZippedFile> members = {{.name = "a", .contents = "aaaa"},
                                     {.name = "b"}};
  std::string bytes = absl::StrCat(
      "front", Zip(members, ZipProgram::kInfoZip, {"-fd", "-z"}, "x\n"));
  ASSERT_OK_AND_ASSIGN(Surveyed whole, SurveyBytes(bytes));
  ASSERT_OK_AND_ASSIGN(Surveyed again, SurveyBytes(bytes));
  EXPECT_EQ(whole.archive["content_id"], again.archive["content_id"]);
  int others = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    std::string other = bytes;
    other[i] ^= 1;
    ASSERT_OK_AND_ASSIGN(Surveyed changed, SurveyBytes(other));
    // Without some of the bytes it is no zip archive any more.
    if (!changed.archive.contains("content_id")) continue;
    ++others;
    EXPECT_NE(changed.archive["content_id"], whole.archive["content_id"]) << i;
  }
  EXPECT_GT(others, 100);
}

TEST(SurveyZipTest, GoesIntoZipArchivesInsideArchives) {
  ASSERT_OK_AND_ASSIGN(std::string separate, TestFile("separate.7z"));
  std::vector<ZippedFile> inner = {{.name = "a", .contents = "aaaa"},
                                   {.name = "b.7z", .contents = separate}};
  std::string inner_zip = Zip(inner, ZipProgram::kInfoZip);
  std::vector<ZippedFile> outer = {{.name = "c", .contents = inner_zip}};
  std::string outer_zip = Zip(outer, ZipProgram::k7Zip);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, SurveyBytes(outer_zip));
  const Json &zip = surveyed.blocks[0]["streams"][0]["members"][0]["archive"];
  ASSERT_OK_AND_ASSIGN(Surveyed alone, SurveyBytes(inner_zip));
  EXPECT_EQ(zip["content_id"], alone.archive["content_id"]);
  const Json &in_zip = zip["block_records"][0]["streams"][1]["members"][0];
  ASSERT_OK_AND_ASSIGN(Surveyed separately, SurveyFile("separate.7z"));
  EXPECT_EQ(in_zip["archive"]["content_id"], separately.archive["content_id"]);

  // The members of a zip inside count as its blocks.
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenBytes(outer_zip, ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(surveyed,
                       Survey(file, {}, uint64_t{1} << 30,
                              {.listed = 9, .opened = 9, .blocks = 1}));
  const Json &few = surveyed.blocks[0]["streams"][0]["members"][0]["archive"];
  EXPECT_THAT(few["block_records"][0]["streams"], SizeIs(1));
  EXPECT_EQ(few["block_records"][0]["unmeasured_blocks"], 1);
  EXPECT_FALSE(few.contains("content_id"));
}

TEST(SurveyZipTest, CountsEachMemberInsideThatItPassesOver) {
  std::vector<ZippedFile> inner;
  for (int i = 0; i < 3000; ++i) {
    // Each second one is empty, which takes no block but 64 KiB.
    inner.push_back(
        {.name = absl::StrCat(i), .contents = i % 2 == 0 ? "" : "a"});
  }
  std::vector<ZippedFile> outer = {
      {.name = "c", .contents = Zip(inner, ZipProgram::kInfoZip)}};
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(outer, ZipProgram::kInfoZip), ::testing::TempDir()));
  auto count = [&](MemberAllowance limits)
      -> absl::StatusOr<std::pair<size_t, uint64_t>> {
    ASSIGN_OR_RETURN(Surveyed surveyed,
                     Survey(file, {}, uint64_t{1} << 30, limits));
    std::pair<size_t, uint64_t> counts;
    const Json &zip = surveyed.blocks[0]["streams"][0]["members"][0]["archive"];
    for (const Json &group : zip["block_records"]) {
      counts.first += group["streams"].size();
      counts.second += NumberIn(group, "unmeasured_blocks");
    }
    return counts;
  };
  EXPECT_THAT(count({.blocks = 10}), IsOkAndHolds(Pair(10, 1490)));
  EXPECT_THAT(count({.bytes = 20}), IsOkAndHolds(Pair(20, 2980)));
}

// Each leaves the record of a failure, which has to be kept. Made here, because
// no program puts all members in one place.
TEST(SurveyZipTest, MembersThatOnlySeemEmptyTakeBlocks) {
  FakeZip inner;
  for (int i = 0; i < 100; ++i) {
    inner.members.push_back(
        {.name = absl::StrCat(i), .level = {}, .offset = 0});
  }
  std::vector<ZippedFile> outer = {{.name = "c", .contents = inner.Bytes()}};
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(outer, ZipProgram::kInfoZip), ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey(file, {}, uint64_t{1} << 30, {.blocks = 10}));
  const Json &group =
      surveyed
          .blocks[0]["streams"][0]["members"][0]["archive"]["block_records"][0];
  EXPECT_THAT(group["streams"], SizeIs(10));
  // The last of the members has the room of all.
  EXPECT_EQ(group["empty_streams"], 1);
  EXPECT_EQ(group["unmeasured_blocks"], 89);
}

TEST(SurveyZipTest, EachEmptyMemberInsideTakesBytes) {
  std::vector<ZippedFile> inner;
  for (int i = 0; i < 100; ++i) inner.push_back({.name = absl::StrCat(i)});
  std::vector<ZippedFile> outer = {
      {.name = "c", .contents = Zip(inner, ZipProgram::kInfoZip)}};
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(outer, ZipProgram::kInfoZip), ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(
      Surveyed surveyed,
      Survey(file, {}, uint64_t{1} << 30, {.bytes = uint64_t{10} << 16}));
  const Json &group =
      surveyed
          .blocks[0]["streams"][0]["members"][0]["archive"]["block_records"][0];
  EXPECT_EQ(group["empty_streams"], 10);
  EXPECT_EQ(group["unmeasured_blocks"], 90);
}

TEST(SurveyZipTest, TheBlocksOfA7zInsideTakeTheirBytes) {
  ASSERT_OK_AND_ASSIGN(std::string separate, TestFile("separate.7z"));
  std::vector<ZippedFile> outer = {{.name = "b", .contents = separate}};
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(outer, ZipProgram::kInfoZip), ::testing::TempDir()));
  // Its blocks are of 100,000 and 600,000 bytes.
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey(file, {}, uint64_t{1} << 30, {.bytes = 100'000}));
  const Json &inside =
      surveyed.blocks[0]["streams"][0]["members"][0]["archive"];
  EXPECT_THAT(inside["block_records"], SizeIs(1));
  EXPECT_EQ(inside["unmeasured_blocks"], 1);
  EXPECT_FALSE(inside.contains("content_id"));
}

TEST(SurveyZipTest, StopsWhileAMemberIsOnlyHashed) {
  // What is encrypted is only hashed.
  std::vector<ZippedFile> members = {
      {.name = "a", .contents = std::string(size_t{200} << 20, 'a')}};
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(members, ZipProgram::k7Zip, {"-mm=Copy", "-psecret"}),
                ::testing::TempDir()));
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {.spacings = {100'000},
                            .spool = {.directory = "/", .limit = 0},
                            .memory = &memory,
                            .stop = &stop};
  // Hashing takes far longer than to start this.
  std::thread stopper([&] { stop.Set(); });
  EXPECT_THAT(
      SurveyArchive(file, options,
                    {.find_block = [](size_t) { return Json(); },
                     .on_block =
                         [](size_t, const Json &) {
                           return absl::InternalError("The group was finished");
                         }}),
      StatusIs(absl::StatusCode::kCancelled));
  stopper.join();
}

TEST(SurveyZipTest, AMemberThatSaysItIsEmptyIsChecked) {
  std::vector<ZippedFile> members = {{.name = "a", .contents = "aaaaaaaa"}};
  std::string bytes = Zip(members, ZipProgram::kInfoZip);
  // Its unpacked size in the directory.
  bytes[bytes.find("PK\x01\x02") + 24] = 0;
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, SurveyBytes(bytes));
  EXPECT_EQ(surveyed.blocks[0]["streams"][0]["reason"], "damaged");
}

TEST(SurveyZipTest, StopsAmongMembersThatItDoesNotMeasure) {
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  stop.Set();
  MeasureOptions options = {.spacings = {100'000},
                            .spool = {.directory = "/", .limit = 0},
                            .memory = &memory,
                            .stop = &stop};
  std::vector<ZippedFile> empty = {{.name = "a"}};
  // The flag is set, and there is nothing but headers to read.
  for (const std::string &bytes :
       {Zip(empty, ZipProgram::kInfoZip), Zip({}, ZipProgram::k7Zip)}) {
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                         OpenBytes(bytes, ::testing::TempDir()));
    EXPECT_THAT(
        SurveyArchive(file, options,
                      {.find_block = [](size_t) { return Json(); },
                       .on_block =
                           [](size_t, const Json &) {
                             return absl::InternalError("A block was finished");
                           }}),
        StatusIs(absl::StatusCode::kCancelled));
  }
}

TEST(SurveyZipTest, GoesOnFromTheGroupsOfAnEarlierRun) {
  std::vector<ZippedFile> members;
  for (int i = 0; i < 2500; ++i) {
    members.push_back({.name = absl::StrCat(i), .contents = "a"});
  }
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      OpenBytes(Zip(members, ZipProgram::kInfoZip), ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey(file));
  ASSERT_THAT(whole.blocks, SizeIs(3));
  EXPECT_THAT(whole.blocks[0]["streams"], SizeIs(1000));
  EXPECT_THAT(whole.blocks[2]["streams"], SizeIs(500));
  ASSERT_OK_AND_ASSIGN(
      Surveyed rest, Survey(file, {whole.blocks[0], Json(), whole.blocks[2]}));
  EXPECT_EQ(rest.archive, whole.archive);
  ASSERT_THAT(rest.blocks, SizeIs(1));
  EXPECT_EQ(rest.blocks[0]["packed_blake3"], whole.blocks[1]["packed_blake3"]);
}

TEST(SurveyZipTest, ALargeMemberIsAGroupOfItsOwn) {
  std::string large(size_t{130} << 20, 'a');
  std::vector<ZippedFile> members = {{.name = "a", .contents = large},
                                     {.name = "b", .contents = large},
                                     {.name = "c", .contents = "c"}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       SurveyBytes(Zip(members, ZipProgram::kInfoZip, {"-0"})));
  ASSERT_THAT(surveyed.blocks, SizeIs(2));
  EXPECT_THAT(surveyed.blocks[1]["streams"], SizeIs(2));
  EXPECT_EQ(surveyed.blocks[0]["streams"][0]["method"], "Copy");
  EXPECT_FALSE(surveyed.blocks[0]["streams"][0].contains("zlib"));
}

}  // namespace
}  // namespace refold
