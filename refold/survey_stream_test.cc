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
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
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
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar3_files.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/real_tar.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "zlib.h"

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

// Bytes that cannot be packed, the same each time.
std::string Noise(size_t size) {
  std::string bytes;
  uint32_t state = 1;
  for (size_t i = 0; i < size; ++i) {
    // Knuth's linear congruential generator.
    state = state * 1'664'525 + 1'013'904'223;
    bytes.push_back(static_cast<char>(state >> 24));
  }
  return bytes;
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
  std::vector<RarredFile> members = {
      {.name = "directory/"},
      {.name = "directory/empty"},
      {.name = "text.txt", .contents = text},
      {.name = "silence.bin", .contents = std::string(3 * 2352, '\0')}};
  std::string bytes = Rar(members, GetParam(), {"-rr"});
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
  std::vector<RarredFile> members = {{.name = "a", .contents = text},
                                     {.name = "b", .contents = "bbb"}};
  std::vector<std::string> files = RarVolumes(members, GetParam(), 1'000);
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

// rar ends no volume of RAR 5 exactly where a member ends.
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

// rar adds nothing to volumes, so it encrypts all members of a set or none.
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

// rar gives no file such attributes.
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
  // It passes over what goes on from nowhere, which rar does not write.
  FakeRar rar = {.members = {{.name = "a", .contents = "a"},
                             {.name = "b", .contents = "b", .continues = true},
                             {.name = "c", .contents = "c"}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["reason"], "could not decode") << block;
  EXPECT_THAT(block["detail"].get<std::string>(),
              ::testing::HasSubstr("too early"));
  EXPECT_EQ(block["member_count"], 1);
  EXPECT_EQ(block["failed_members"],
            Json({{"could not decode", 1}, {"not reached", 1}}));
}

// No program writes a wrong size.
TEST_P(SurveyRarTest, OnlyWhatIsStoredShowsThatItIsDamaged) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = "aaa", .size = 5}}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({rar.Bytes()}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 0) << surveyed.blocks[0];
  // libarchive reads RAR 5, and what it says may be a fault of its own.
  EXPECT_EQ(surveyed.blocks[0]["failed_members"],
            Json({{GetParam() == 4 ? "damaged" : "could not decode", 1}}));
}

// Members as RAR 4 packs them, with codes and filters at random that rar itself
// writes seldom or never.
std::vector<FakeRarMember> PackedMembers(uint32_t seed) {
  std::vector<FakeRarMember> members;
  for (Rar3File &file : RandomRar3Files(seed)) {
    members.push_back({.name = absl::StrCat(members.size()),
                       .contents = std::move(file.contents),
                       .packed = std::move(file.packed),
                       .method = 5,
                       .solid = file.solid});
  }
  return members;
}

TEST(SurveyStreamTest, UnpacksEveryMemberOfRar4) {
  for (uint32_t seed = 0; seed < 8; ++seed) {
    FakeRar rar = {.format = 4, .members = PackedMembers(seed), .solid = true};
    for (const std::vector<std::string> &files :
         {std::vector<std::string>{rar.Bytes()}, rar.Volumes(20'000)}) {
      ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
      ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
      const Json &block = surveyed.blocks[0];
      EXPECT_FALSE(block.contains("reason")) << block["detail"];
      EXPECT_FALSE(block.contains("failed_members"))
          << seed << block["failed_members"];
      ASSERT_THAT(block["members"], SizeIs(rar.members.size()));
      for (size_t i = 0; i < rar.members.size(); ++i) {
        EXPECT_EQ(block["members"][i]["blake3"],
                  Blake3Of(rar.members[i].contents));
      }
      ASSERT_THAT(block["packed_blake3"], SizeIs(files.size()));
      for (size_t i = 0; i < files.size(); ++i) {
        EXPECT_EQ(block["packed_blake3"][i], Blake3Of(files[i]));
      }
    }
  }
}

// Two solid files behind one that is not.
std::vector<FakeRarMember> SolidMembers() {
  Rar3Encoder encoder(1);
  std::vector<FakeRarMember> members;
  for (std::string_view name : {"a", "b", "c"}) {
    std::string contents =
        absl::StrCat("a text that is long enough to come again", name);
    encoder.Begin(/*solid=*/!members.empty());
    encoder.Add({.contents = contents});
    members.push_back({.name = std::string(name),
                       .contents = contents,
                       .packed = encoder.End(),
                       .method = 3,
                       .solid = !members.empty()});
  }
  return members;
}

// rar encrypts no member in the middle of a solid block alone.
TEST(SurveyStreamTest, ASolidMemberOfRar4NeedsThoseBeforeIt) {
  FakeRar rar = {.format = 4, .members = SolidMembers(), .solid = true};
  // One that is stored is not in their way.
  rar.members.insert(rar.members.begin() + 1,
                     {.name = "stored", .contents = "stored", .solid = true});
  ASSERT_OK_AND_ASSIGN(Surveyed good, Survey({rar.Bytes()}));
  EXPECT_EQ(good.blocks[0]["member_count"], 4) << good.blocks[0];

  rar.members[2].encrypted = true;
  ASSERT_OK_AND_ASSIGN(Surveyed encrypted, Survey({rar.Bytes()}));
  EXPECT_EQ(encrypted.blocks[0]["member_count"], 2) << encrypted.blocks[0];
  EXPECT_EQ(encrypted.blocks[0]["failed_members"],
            Json({{"could not decode", 1}, {"encrypted", 1}}));

  // The next that is not solid begins anew.
  std::vector<FakeRarMember> more = SolidMembers();
  rar.members.insert(rar.members.end(), more.begin(), more.end());
  ASSERT_OK_AND_ASSIGN(Surveyed again, Survey({rar.Bytes()}));
  EXPECT_EQ(again.blocks[0]["member_count"], 5) << again.blocks[0];
}

TEST(SurveyStreamTest, AWrongDecoderIsNotTakenForDamage) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(1'000, 'a'), .switches = {"-m3"}}};
  std::string bytes = Rar(members, 4);
  InvertRarredFile(0, bytes);
  ASSERT_OK_AND_ASSIGN(Surveyed packed, Survey({bytes}));
  EXPECT_EQ(packed.blocks[0]["failed_members"],
            Json({{"could not decode", 1}}));
  members[0].switches.clear();
  bytes = Rar(members, 4);
  InvertRarredFile(0, bytes);
  ASSERT_OK_AND_ASSIGN(Surveyed stored, Survey({bytes}));
  EXPECT_EQ(stored.blocks[0]["failed_members"], Json({{"damaged", 1}}));
}

// At every level, solid or not, with a dictionary that is smaller than the
// files, and in volumes.
TEST_P(SurveyRarTest, UnpacksWhatRarPacks) {
  std::vector<RarredFile> members = {{.name = "directory/"}};
  for (std::string_view name : {"text.txt", "code.bin", "mixed.bin"}) {
    ASSERT_OK_AND_ASSIGN(std::string contents, TestFile(name));
    members.push_back(
        {.name = std::string(name), .contents = std::move(contents)});
  }
  members.push_back({.name = "small", .contents = "a small one"});
  members.push_back({.name = "zeros", .contents = std::string(200'000, 0)});
  std::string dictionary = GetParam() == 4 ? "-md64k" : "-md128k";
  for (const std::vector<std::string> &switches :
       std::vector<std::vector<std::string>>{{"-m1"},
                                             {"-m2"},
                                             {"-m3"},
                                             {"-m4"},
                                             {"-m5"},
                                             {"-m5", dictionary},
                                             {"-m3", "-s"},
                                             {"-m5", "-s"},
                                             {"-m5", "-s", "-rr"}}) {
    std::vector<std::string> volumes =
        RarVolumes(members, GetParam(), 100'000, switches);
    ASSERT_THAT(volumes, SizeIs(Ge(3)));
    for (const std::vector<std::string> &files :
         {std::vector<std::string>{Rar(members, GetParam(), switches)},
          volumes}) {
      SCOPED_TRACE(absl::StrCat(switches[0], switches.back(), files.size()));
      ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
      EXPECT_EQ(surveyed.archive["files"], 6) << surveyed.archive;
      EXPECT_EQ(surveyed.archive["directories"], 1);
      ASSERT_THAT(surveyed.blocks, SizeIs(1));
      const Json &block = surveyed.blocks[0];
      EXPECT_FALSE(Has(block, "reason")) << block;
      EXPECT_FALSE(Has(block, "failed_members")) << block["failed_members"];
      ASSERT_THAT(block["members"], SizeIs(5));
      for (size_t i = 0; i < 5; ++i) {
        EXPECT_EQ(block["members"][i]["blake3"],
                  Blake3Of(members[i + 1].contents))
            << members[i + 1].name;
      }
      EXPECT_EQ(block["checked"], block["unpacked"]);
    }
  }
}

// Each size moves the ends of all volumes, so that some fall between two
// compressed blocks, some within the few bytes that begin a block, and some
// last volumes are very short.
TEST_P(SurveyRarTest, UnpacksVolumesThatEndAnywhere) {
  std::vector<RarredFile> members;
  for (std::string_view name : {"text.txt", "code.bin"}) {
    ASSERT_OK_AND_ASSIGN(std::string contents, TestFile(name));
    members.push_back(
        {.name = std::string(name), .contents = std::move(contents)});
  }
  // Each is a block, or more, by itself.
  std::string noise = absl::BytesToHexString(Noise(16'000));
  for (size_t i = 0; i < 40; ++i) {
    members.push_back({.name = absl::StrCat("small", i),
                       .contents = noise.substr(i * 800, 800)});
  }
  for (size_t bytes = 1000; bytes < 1048; ++bytes) {
    SCOPED_TRACE(bytes);
    std::vector<std::string> switches = {"-m5"};
    if (bytes % 2 == 0) switches.push_back("-s");
    std::vector<std::string> volumes =
        RarVolumes(members, GetParam(), bytes, switches);
    ASSERT_THAT(volumes, SizeIs(Ge(100)));
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(volumes));
    ASSERT_THAT(surveyed.blocks, SizeIs(1));
    const Json &block = surveyed.blocks[0];
    EXPECT_FALSE(Has(block, "reason")) << block.value("detail", "");
    EXPECT_FALSE(Has(block, "failed_members")) << block.value("detail", "");
    // It has each member's CRC-32, and all of them matched.
    EXPECT_EQ(block["member_count"], members.size());
    EXPECT_EQ(block["checked"], block["unpacked"]);
  }
}

// The last match of the first file goes beyond half of the dictionary, where
// libarchive pauses, and nothing is left when it goes on.
TEST_P(SurveyRarTest, UnpacksAFileThatEndsAtAPause) {
  ASSERT_OK_AND_ASSIGN(std::string text, TestFile("text.txt"));
  text.resize(20'000);
  std::vector<RarredFile> members = {
      {.name = "pause", .contents = text + std::string(46'000, '\0')},
      {.name = "small", .contents = "a small one"},
      {.name = "last", .contents = std::move(text)}};
  std::vector<std::string> switches = {"-m5",
                                       GetParam() == 4 ? "-md64k" : "-md128k"};
  for (const std::vector<std::string> &files :
       {std::vector<std::string>{Rar(members, GetParam(), switches)},
        RarVolumes(members, GetParam(), 3'000, switches)}) {
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
    ASSERT_THAT(surveyed.blocks, SizeIs(1));
    const Json &block = surveyed.blocks[0];
    EXPECT_FALSE(Has(block, "reason"))
        << files.size() << block.value("detail", "");
    EXPECT_EQ(block["member_count"], 3) << files.size();
    EXPECT_EQ(block["checked"], block["unpacked"]);
  }
}

// It has a BLAKE2sp of the file in place of a CRC-32, so libarchive alone
// checks the file.
TEST(SurveyStreamTest, NoDamageIsPassedOverInAFileThatEndsAtAPause) {
  ASSERT_OK_AND_ASSIGN(std::string text, TestFile("text.txt"));
  text.resize(20'000);
  text.resize(66'000);
  std::vector<RarredFile> members = {
      {.name = "pause", .contents = std::move(text)}};
  std::string good = Rar(members, 5, {"-m5", "-md128k", "-htb"});
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey({good}));
  EXPECT_EQ(whole.blocks[0]["member_count"], 1) << whole.blocks[0];
  // The headers are far shorter than 200 bytes.
  for (size_t place = 200; place + 200 < good.size(); place += 100) {
    std::string damaged = good;
    damaged[place] ^= 1;
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({damaged}));
    ASSERT_THAT(surveyed.blocks, SizeIs(1));
    EXPECT_EQ(surveyed.blocks[0]["failed_members"],
              Json({{"could not decode", 1}}))
        << place;
  }
}

// Damage in the record of a filter can have it take more bytes than the
// dictionary holds. libarchive waited for them without end.
TEST(SurveyStreamTest, DamageInAFilterEnds) {
  ASSERT_OK_AND_ASSIGN(std::string code, TestFile("code.bin"));
  code.resize(66'000);
  std::vector<RarredFile> members = {{.name = "code.bin", .contents = code}};
  std::string good = Rar(members, 5, {"-m5", "-md128k"});
  bool had_long_filter = false;
  // The record is near the start of the first block.
  for (size_t place = 200; place < 260; ++place) {
    SCOPED_TRACE(place);
    std::string damaged = good;
    damaged[place] ^= 0x10;
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({damaged}));
    ASSERT_THAT(surveyed.blocks, SizeIs(1));
    const Json &block = surveyed.blocks[0];
    if (!Has(block, "reason") && !Has(block, "failed_members")) {
      // Some bits have no use.
      EXPECT_EQ(block["members"][0]["blake3"], Blake3Of(code));
    }
    had_long_filter |= absl::StrContains(block.dump(), "A filter needs more");
  }
  EXPECT_TRUE(had_long_filter);
}

// rar filters 64 KiB at a time, and here a few bytes are left for the last.
TEST_P(SurveyRarTest, UnpacksAFilterOfFewBytes) {
  std::string ramp;
  for (int i = 0; i < 65'536 + 4; ++i) ramp += static_cast<char>(i * 3);
  std::vector<RarredFile> members;
  for (size_t behind = 1; behind <= 4; ++behind) {
    members.push_back({.name = absl::StrCat(behind),
                       .contents = ramp.substr(0, 65'536 + behind)});
  }
  // The filter is for sound of 8 channels.
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({Rar(members, GetParam(), {"-m3", "-mc8D+"})}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(Has(block, "reason")) << block.value("detail", "");
  EXPECT_FALSE(Has(block, "failed_members")) << block["failed_members"];
  EXPECT_EQ(block["member_count"], 4);
  EXPECT_EQ(block["checked"], block["unpacked"]);
}

// What rar puts at the end of each volume is not taken for the file's.
TEST_P(SurveyRarTest, UnpacksAStoredFileOfASolidArchiveInVolumes) {
  ASSERT_OK_AND_ASSIGN(std::string code, TestFile("code.bin"));
  std::vector<RarredFile> members = {{.name = "a", .contents = code},
                                     {.name = "b.jpg", .contents = code},
                                     {.name = "c", .contents = code}};
  std::vector<std::string> files =
      RarVolumes(members, GetParam(), 50'000, {"-m3", "-msjpg", "-s"});
  ASSERT_THAT(files, SizeIs(Ge(3)));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(Has(block, "reason")) << block.value("detail", "");
  EXPECT_EQ(block["member_count"], 3);
  EXPECT_EQ(block["checked"], 600'000);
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

// Rar 6.20 writes none of these, except that a file of over 64 MiB gets such a
// dictionary, which is too large for a test.
TEST(SurveyStreamTest, ReadsNothingOfWhatItCannotUnpack) {
  struct Case {
    FakeRar rar;
    std::string_view reason;
  };
  FakeRarMember first = {.name = "a", .contents = "aaa"};
  FakeRarMember version7 = {
      .name = "b", .contents = "bbb", .method = 3, .version = 70};
  FakeRarMember large = {
      .name = "b", .contents = "bbb", .method = 3, .dictionary_bits = 10};
  FakeRarMember unknown = {
      .name = "b", .contents = "bbb", .unknown_size = true};
  for (const Case &one :
       {Case{{.members = {first, first}, .metadata = true},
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
  std::vector<RarredFile> members = {{.name = "first", .contents = "first"},
                                     {.name = "encrypted",
                                      .contents = std::string(5'000, 'x'),
                                      .switches = {"-m3", "-psecret"}},
                                     {.name = "last", .contents = "last"}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Rar(members, GetParam())}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(surveyed.archive["encrypted"], true);
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(block.contains("reason")) << block;
  EXPECT_EQ(block["failed_members"], Json({{"encrypted", 1}}));
  EXPECT_THAT(block["members"], SizeIs(2));
  EXPECT_TRUE(surveyed.archive.contains("content_id"));
}

// Rar 6.20 does not write the method of RAR 2.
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
  std::vector<RarredFile> members = {{.name = "first", .contents = "first"},
                                     {.name = "packed",
                                      .contents = std::string(5'000, 'x'),
                                      .switches = {"-m3"}},
                                     {.name = "stored", .contents = "x"},
                                     {.name = "last", .contents = "last"}};
  std::string bytes = Rar(members, GetParam());
  InvertRarredFile(1, bytes);
  InvertRarredFile(2, bytes);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["members"][0]["blake3"], Blake3Of("first")) << block;
  uint64_t failed = 0;
  for (const Json &count : block["failed_members"]) {
    failed += count.get<uint64_t>();
  }
  EXPECT_EQ(block["member_count"].get<uint64_t>() + failed, 4) << block;
  EXPECT_GE(NumberIn(block["failed_members"], "could not decode"), 1) << block;
  // The one that is stored.
  EXPECT_EQ(NumberIn(block["failed_members"], "damaged"),
            GetParam() == 4 ? 1 : 0);
  // The files are read to their ends all the same.
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(bytes)}));
}

TEST(SurveyStreamTest, DescribesATarArchive) {
  std::vector<TarMember> members = {
      {.name = "directory/", .type = '5'},
      {.name = "text.txt", .contents = std::string(300'000, 'a')},
      {.name = "text.txt", .contents = "twice"},
      {.name = "link", .type = '2'},
      {.name = "empty"}};
  std::string bytes = Tar(members);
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

class SurveyTarFormatTest : public ::testing::TestWithParam<std::string> {};
INSTANTIATE_TEST_SUITE_P(Formats, SurveyTarFormatTest,
                         ::testing::Values("gnu", "oldgnu", "pax", "ustar",
                                           "v7"));

TEST_P(SurveyTarFormatTest, ReadsTheMembers) {
  // Only these have room for a longer name.
  bool long_names = GetParam() != "ustar" && GetParam() != "v7";
  std::vector<TarMember> members = {
      {.name = std::string(long_names ? 200 : 90, 'n'), .contents = "one"},
      {.name = "link", .type = '2'},
      {.name = "b", .contents = std::string(3'000, 'b')}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members, GetParam())}));
  EXPECT_EQ(surveyed.archive["format"], "tar") << surveyed.archive;
  EXPECT_EQ(surveyed.archive["files"], 3);
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(Has(block, "reason")) << block;
  EXPECT_EQ(block["links"], 1);
  ASSERT_THAT(block["members"], SizeIs(2));
  EXPECT_EQ(block["members"][0]["blake3"], Blake3Of("one"));
  EXPECT_EQ(block["members"][1]["blake3"], Blake3Of(std::string(3'000, 'b')));
  // One in another is found, too.
  std::vector<TarMember> outer = {
      {.name = "a", .contents = Tar(members, GetParam())}};
  ASSERT_OK_AND_ASSIGN(Surveyed nested, Survey({Tar(outer)}));
  const Json &inside = nested.blocks[0]["members"][0];
  ASSERT_TRUE(inside.contains("archive")) << inside;
  EXPECT_EQ(inside["archive"]["format"], "tar") << inside;
}

// The oldest format has no signature, and its first bytes are a name.
TEST(SurveyStreamTest, ATarWhoseFirstNameLooksLikeAnotherTypeIsATar) {
  std::vector<TarMember> members = {{.name = "MZ.txt", .contents = "text"}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members, "v7")}));
  EXPECT_EQ(surveyed.archive["format"], "tar") << surveyed.archive;
}

TEST(SurveyStreamTest, SaysThatATarArchiveIsCut) {
  std::vector<TarMember> members = {
      {.name = "a", .contents = "a"},
      {.name = "b", .contents = std::string(5'000, 'b')}};
  std::string bytes = Tar(members);
  bytes.resize(3'000);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({bytes}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  EXPECT_EQ(surveyed.blocks[0]["reason"], "damaged");
  EXPECT_THAT(surveyed.blocks[0]["members"], SizeIs(1));
}

// This header of a tar archive for a file of another type and size.
std::string TarHeader(std::string header, char type, size_t size) {
  header.replace(124, 11, absl::StrFormat("%011o", size));
  header[156] = type;
  header.replace(148, 8, 8, ' ');
  uint32_t sum = 0;
  for (char byte : header) sum += static_cast<uint8_t>(byte);
  header.replace(148, 6, absl::StrFormat("%06o", sum));
  return header;
}

constexpr size_t kTarBlock = 512;

void PadTar(std::string &tar) {
  tar.resize((tar.size() + kTarBlock - 1) / kTarBlock * kTarBlock);
}

// A small compressed file can hold any of these three. The programs write none
// of them, so they are made from what the programs do write.
TEST(SurveyStreamTest, HasALimitForTheMapsOfSparseFiles) {
  constexpr size_t kEntries = 4'000'001;
  std::vector<TarMember> members = {
      {.name = "a", .contents = "text", .sparse_size = 1 << 20}};
  std::string tar = Tar(members, "pax");
  size_t map = tar.find("\n0\n");
  ASSERT_NE(map, std::string::npos);
  size_t begin = map / kTarBlock * kTarBlock;
  std::string body = absl::StrCat(kEntries, "\n");
  for (size_t i = 0; i < kEntries; ++i) body += "0\n0\n";
  PadTar(body);
  std::string header =
      TarHeader(tar.substr(begin - kTarBlock, kTarBlock), '0', body.size());
  std::string large = absl::StrCat(tar.substr(0, begin - kTarBlock), header,
                                   body, std::string(2 * kTarBlock, '\0'));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({large}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["reason"], "unsupported") << surveyed.blocks[0];
}

// A tar archive of `files` files, before each of which is a header of this type
// with this body.
std::string TarWithHeaders(char type, std::string_view body, size_t files = 1) {
  std::vector<TarMember> members = {{.name = "a", .contents = "text"}};
  std::string file = Tar(members, "ustar");
  std::string one = absl::StrCat(
      TarHeader(file.substr(0, kTarBlock), type, body.size()), body);
  PadTar(one);
  one += file.substr(0, 2 * kTarBlock);
  std::string tar;
  for (size_t i = 0; i < files; ++i) tar += one;
  return tar + std::string(2 * kTarBlock, '\0');
}

TEST(SurveyStreamTest, HasALimitForTheAttributesOfAFileInATar) {
  std::string records;
  while (records.size() <= size_t{64} << 20) records += "20 SCHILY.xattr.a=b\n";
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({TarWithHeaders('x', records)}));
  EXPECT_EQ(surveyed.blocks[0]["reason"], "unsupported") << surveyed.blocks[0];
}

TEST(SurveyStreamTest, TheLimitForAttributesIsForEachFileOfATar) {
  constexpr size_t kValue = 10'000'000;
  std::string record =
      absl::StrCat("SCHILY.xattr.a=", std::string(kValue, 'b'));
  // The length has 8 digits, and a space and a newline are in it too.
  record = absl::StrCat(record.size() + 10, " ", record, "\n");
  std::string records = record + record + record + record;
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({TarWithHeaders('x', records, 2)}));
  EXPECT_FALSE(Has(surveyed.blocks[0], "reason")) << surveyed.blocks[0];
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 2);
}

// Without a limit this takes minutes, as the time grows with the square of the
// entries.
TEST(SurveyStreamTest, HasALimitForTheAccessListsOfAFileInATar) {
  std::string records;
  for (int user = 100'000; user < 300'000; ++user) {
    absl::StrAppend(&records, "37 SCHILY.acl.access=user:", user, ":rwx\n");
  }
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({TarWithHeaders('x', records)}));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 1) << surveyed.blocks[0];
}

// Those of Solaris are in a header of their own.
TEST(SurveyStreamTest, HasALimitForTheAccessListsOfSolarisInATar) {
  constexpr int kEntries = 60'000;
  std::string list = absl::StrFormat("1%06o", kEntries);
  list.push_back('\0');
  for (int user = 0; user < kEntries; ++user) {
    absl::StrAppend(&list, user == 0 ? "" : ",", "user:", user, ":rwx");
  }
  list.push_back('\0');
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({TarWithHeaders('A', list, 10)}));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 10) << surveyed.blocks[0];
}

TEST(SurveyStreamTest, SaysThatTheHeaderOfA7zIsTooLarge) {
  constexpr uint32_t kFiles = 10'000'001;
  auto little_endian = [](uint64_t value, size_t bytes) {
    std::string out;
    for (size_t i = 0; i < bytes; ++i) {
      out.push_back(static_cast<char>(value >> (8 * i) & 0xFF));
    }
    return out;
  };
  auto crc_of = [&](const std::string &bytes) {
    return little_endian(crc32(0, bedrock::BlobOf(bytes).data(),
                               static_cast<uInt>(bytes.size())),
                         4);
  };
  // Files without contents, as in archive_7z_test.
  std::string empty((kFiles + 7) / 8, '\xFF');
  std::string header =
      absl::StrCat("\x01\x05\xFF", little_endian(kFiles, 8), "\x0E\xFF",
                   little_endian(empty.size(), 8), empty, std::string(2, '\0'));
  std::string start = absl::StrCat(
      little_endian(0, 8), little_endian(header.size(), 8), crc_of(header));
  ASSERT_OK_AND_ASSIGN(
      Surveyed surveyed,
      Survey({absl::StrCat("7z\xBC\xAF\x27\x1C", std::string("\0\4", 2),
                           crc_of(start), start, header)}));
  EXPECT_EQ(surveyed.archive["reason"], "header too large");
}

TEST(SurveyStreamTest, HasALimitForTheHolesOfSparseFiles) {
  std::vector<TarMember> members = {
      {.name = "days", .contents = "a", .sparse_size = uint64_t{1} << 43},
      {.name = "short", .contents = "b", .sparse_size = 1'000'000},
      {.name = "none", .contents = "c"}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members)}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["failed_members"], Json({{"sparse and too large", 1}}))
      << block;
  EXPECT_EQ(block["unpacked"], 1'000'001);
}

TEST(SurveyStreamTest, OnlyHolesAreTakenFromTheAllowance) {
  std::vector<TarMember> members = {
      {.name = "a", .contents = std::string(5'000, 'a')},
      {.name = "b", .contents = std::string(5'000, 'b')}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({Tar(members)}, {.members = {.bytes = 100}}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 2) << surveyed.blocks[0];
}

// Every program that compresses tar archives.
class SurveyCompressedTarTest : public ::testing::TestWithParam<std::string> {};
INSTANTIATE_TEST_SUITE_P(Programs, SurveyCompressedTarTest,
                         ::testing::Values("gzip", "bzip2", "xz", "zstd"));

std::string TwoFiles() {
  std::vector<TarMember> members = {
      {.name = "a", .contents = std::string(5'000, 'a')},
      {.name = "d/", .type = '5'},
      {.name = "b.txt", .contents = std::string(300'000, 'b')}};
  return Tar(members);
}

TEST_P(SurveyCompressedTarTest, DescribesTheArchiveInIt) {
  std::string tar = TwoFiles();
  std::string packed = Compressed(tar, GetParam());
  ASSERT_LT(packed.size(), tar.size());
  ASSERT_OK_AND_ASSIGN(Surveyed plain, Survey({tar}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  EXPECT_EQ(surveyed.archive["format"], "tar") << surveyed.archive;
  EXPECT_EQ(surveyed.archive["compression"], GetParam());
  EXPECT_EQ(surveyed.archive["files"], 3);
  EXPECT_EQ(surveyed.archive["directories"], 1);
  EXPECT_TRUE(surveyed.archive.contains("content_id"));
  ASSERT_THAT(surveyed.blocks, SizeIs(1));
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(Has(block, "reason")) << block;
  EXPECT_EQ(block["method"], GetParam() + " tar");
  EXPECT_EQ(block["packed"], packed.size());
  EXPECT_EQ(block["unpacked"], 305'000);
  EXPECT_EQ(block["tar_bytes"], tar.size());
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(packed)}));
  EXPECT_EQ(block["unpacked_blake3"], Blake3Of(tar));
  EXPECT_EQ(block["members"], plain.blocks[0]["members"]);
  EXPECT_EQ(block.contains("zlib"), GetParam() == "gzip");
  EXPECT_FALSE(block.contains("packed_after_end")) << block;
}

TEST_P(SurveyCompressedTarTest, LooksIntoOneInAnotherArchive) {
  std::string packed = Compressed(TwoFiles(), GetParam());
  std::string no_tar = Compressed(std::string(300'000, 'x'), GetParam());
  std::vector<TarMember> members = {{.name = "a", .contents = packed},
                                    {.name = "b", .contents = no_tar}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members)}));
  const Json &found = surveyed.blocks[0]["members"];
  ASSERT_THAT(found, SizeIs(2));
  EXPECT_EQ(found[0]["type"], GetParam());
  EXPECT_EQ(found[0]["archive"]["compression"], GetParam()) << found[0];
  EXPECT_EQ(found[0]["archive"]["block_records"][0]["member_count"], 2);
  EXPECT_FALSE(found[1].contains("archive")) << found[1];
}

TEST_P(SurveyCompressedTarTest, SaysThatItIsDamaged) {
  // More than two blocks of bzip2, of which the last is cut.
  std::string noise = Noise(2'000'000);
  std::vector<TarMember> members = {
      {.name = "a", .contents = std::string(5'000, 'a')},
      {.name = "b", .contents = noise.substr(0, 1'000'000)},
      {.name = "c", .contents = noise.substr(1'000'000)}};
  std::string packed = Compressed(Tar(members), GetParam());
  packed.resize(packed.size() - 100'000);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1)) << surveyed.archive;
  const Json &block = surveyed.blocks[0];
  EXPECT_EQ(block["reason"], "damaged") << block;
  // What comes before the damage is measured.
  EXPECT_EQ(block["member_count"], 2);
  EXPECT_FALSE(block.contains("unpacked_blake3"));
  EXPECT_FALSE(block.contains("zlib"));
  // The file's own bytes could all be read.
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(packed)}));
}

TEST_P(SurveyCompressedTarTest, SaysThatItHoldsNoTar) {
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({Compressed("Not a tar", GetParam())}));
  EXPECT_EQ(surveyed.archive["reason"], "compressed, but no tar archive");
  EXPECT_THAT(surveyed.blocks, SizeIs(0));
}

TEST_P(SurveyCompressedTarTest, SaysThatOneIsCutBeforeItsFirstFile) {
  std::string packed = Compressed(TwoFiles(), GetParam());
  packed.resize(20);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  EXPECT_EQ(surveyed.archive["reason"], "damaged") << surveyed.archive;
}

TEST_P(SurveyCompressedTarTest, IsNoTarIfItOnlyBeginsWithZeros) {
  // As a CD's image does.
  std::string image = std::string(32'768, '\0') + std::string(100'000, 'x');
  std::string packed = Compressed(image, GetParam());
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  EXPECT_EQ(surveyed.archive["reason"], "compressed, but no tar archive");
  std::vector<TarMember> members = {{.name = "a", .contents = packed}};
  ASSERT_OK_AND_ASSIGN(Surveyed outer, Survey({Tar(members)}));
  EXPECT_FALSE(outer.blocks[0]["members"][0].contains("archive"));
}

TEST_P(SurveyCompressedTarTest, CountsWhatIsBehindIt) {
  std::string packed = Compressed(TwoFiles(), GetParam()) + "garbage";
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1)) << surveyed.archive;
  const Json &block = surveyed.blocks[0];
  EXPECT_FALSE(Has(block, "reason")) << block;
  EXPECT_EQ(block["packed_after_end"], 7);
  EXPECT_EQ(block["packed_blake3"], Json({Blake3Of(packed)}));
}

TEST_P(SurveyCompressedTarTest, IsKnownByALongBlock) {
  // bzip2 unpacks no byte of a block before it has the whole.
  std::vector<TarMember> one = {{.name = "n", .contents = Noise(2'000'000)}};
  std::vector<TarMember> members = {
      {.name = "a", .contents = Compressed(Tar(one), GetParam())}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members)}));
  const Json &found = surveyed.blocks[0]["members"][0];
  ASSERT_TRUE(found.contains("archive")) << found;
  EXPECT_EQ(found["archive"]["block_records"][0]["member_count"], 1);
}

TEST(SurveyStreamTest, CountsTheTimeOfAllThatIsUnpacked) {
  // bzip2 unpacks the whole first archive before its first header is known,
  // which takes any machine many times as long as this.
  constexpr double kLittle = 0.005;
  std::string noise = Noise(4'000'000);
  std::vector<TarMember> one = {
      {.name = "n", .contents = noise.substr(0, 800'000)}};
  ASSERT_OK_AND_ASSIGN(Surveyed first, Survey({Compressed(Tar(one), "bzip2")}));
  ASSERT_THAT(first.blocks, SizeIs(1)) << first.archive;
  double opening = first.blocks[0]["decode_cpu_seconds"];
  EXPECT_GT(opening, kLittle);
  // This has five such blocks, all but one of them behind the last member.
  std::vector<TarMember> small = {{.name = "s", .contents = "text"}};
  ASSERT_OK_AND_ASSIGN(Surveyed second,
                       Survey({Compressed(Tar(small) + noise, "bzip2")}));
  ASSERT_THAT(second.blocks, SizeIs(1)) << second.archive;
  EXPECT_GT(second.blocks[0]["decode_cpu_seconds"], 2 * opening);
}

TEST(SurveyStreamTest, SaysThatACompressedMemberNeedsTooLargeADictionary) {
  // A zstd file with a window of 2 GiB. Made here, because the program would
  // take gigabytes of memory to write one.
  std::string bytes("\x28\xB5\x2F\xFD\0\xA8\x09\0\0x", 10);
  std::vector<TarMember> members = {{.name = "a", .contents = bytes}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(members)}));
  const Json &found = surveyed.blocks[0]["members"][0];
  ASSERT_TRUE(found.contains("archive")) << found;
  EXPECT_EQ(found["archive"]["reason"], "unsupported");
  // It counts as one that was looked into.
  members.push_back(members[0]);
  ASSERT_OK_AND_ASSIGN(Surveyed few,
                       Survey({Tar(members)}, {.members = {.opened = 1}}));
  EXPECT_FALSE(few.blocks[0]["members"][1].contains("archive"));
}

TEST(SurveyStreamTest, KnowsAZstdFileThatBeginsWithAPassedOverFrame) {
  // Made here, because the program writes no such frame.
  std::string skipped("\x50\x2A\x4D\x18\1\0\0\0a", 9);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({skipped + Compressed(TwoFiles(), "zstd")}));
  EXPECT_EQ(surveyed.archive["compression"], "zstd") << surveyed.archive;
}

TEST(SurveyStreamTest, ChecksTheSumOfAGzipFile) {
  std::string packed = Compressed(TwoFiles(), "gzip");
  packed[packed.size() - 8] ^= 1;
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1)) << surveyed.archive;
  EXPECT_EQ(surveyed.blocks[0]["reason"], "damaged") << surveyed.blocks[0];
  EXPECT_EQ(surveyed.blocks[0]["member_count"], 2);
  EXPECT_FALSE(surveyed.blocks[0].contains("packed_after_end"));
  packed.resize(packed.size() - 5);
  ASSERT_OK_AND_ASSIGN(Surveyed cut, Survey({packed}));
  EXPECT_EQ(cut.blocks[0]["reason"], "damaged") << cut.blocks[0];
}

TEST(SurveyStreamTest, SaysWhetherZlibMakesTheGzipFileAgain) {
  std::string packed = Compressed(TwoFiles(), "gzip");
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({packed}));
  ASSERT_THAT(surveyed.blocks, SizeIs(1)) << surveyed.archive;
  const Json &block = surveyed.blocks[0];
  ASSERT_TRUE(block.contains("zlib")) << block;
  EXPECT_FALSE(block["zlib"]["settings"].empty()) << block;
  EXPECT_EQ(block["zlib"]["complete"], true);
  EXPECT_EQ(block["gzip"]["flags"], 0);

  // With all that a header can have: an extra field, a name, a comment and a
  // checksum. Made here, because gzip itself writes only the name.
  std::string header = packed.substr(0, 10);
  header[3] = 2 + 4 + 8 + 16;
  header += std::string("\x03\0abcname\0comment\0", 18);
  uint64_t sum = crc32(0, bedrock::BlobOf(header).data(),
                       static_cast<uInt>(header.size()));
  header.push_back(static_cast<char>(sum));
  header.push_back(static_cast<char>(sum >> 8));
  std::string longer = header + packed.substr(10);
  ASSERT_OK_AND_ASSIGN(Surveyed other, Survey({longer}));
  ASSERT_THAT(other.blocks, SizeIs(1)) << other.archive;
  ASSERT_TRUE(other.blocks[0].contains("zlib")) << other.blocks[0];
  EXPECT_EQ(other.blocks[0]["zlib"], block["zlib"]) << other.blocks[0];
  EXPECT_EQ(other.blocks[0]["gzip"]["flags"], 30);
}

TEST(SurveyStreamTest, SaysThatMoreIsBehindACompressedArchive) {
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({Compressed(TwoFiles(), "gzip") + "garbage"}));
  EXPECT_EQ(surveyed.blocks[0]["packed_after_end"], 7) << surveyed.blocks[0];
  std::string two = TwoFiles();
  ASSERT_OK_AND_ASSIGN(Surveyed inside,
                       Survey({Compressed(two + "garbage", "xz")}));
  EXPECT_EQ(inside.blocks[0]["bytes_after_end"], 7) << inside.blocks[0];
}

TEST(SurveyStreamTest, LimitsWhatAnArchiveInsideUnpacksTo) {
  std::string packed = Compressed(TwoFiles(), "gzip");
  std::vector<TarMember> members = {{.name = "a", .contents = packed}};
  std::string outer = Tar(members);
  Limits limits = {.members = {.bytes = 200'000}};
  ASSERT_OK_AND_ASSIGN(Surveyed inside, Survey({outer}, limits));
  const Json &block =
      inside.blocks[0]["members"][0]["archive"]["block_records"][0];
  EXPECT_EQ(block["reason"], "unpacks to too much") << block;
  // One that was given is unpacked whole.
  ASSERT_OK_AND_ASSIGN(Surveyed given, Survey({packed}, limits));
  EXPECT_FALSE(Has(given.blocks[0], "reason"));
}

TEST(SurveyStreamTest, CopiesACompressedFileOnlyIfItIsATar) {
  // They are longer than what is looked at first.
  std::string noise = Noise(3'000'000);
  std::vector<TarMember> one = {{.name = "n", .contents = noise}};
  std::vector<TarMember> members = {
      {.name = "a", .contents = Compressed(noise, "gzip")},
      {.name = "b", .contents = Compressed(Tar(one), "gzip")}};
  std::string outer = Tar(members);
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey({outer}));
  const Json &found = whole.blocks[0]["members"];
  EXPECT_FALSE(found[0].contains("archive"));
  EXPECT_EQ(found[1]["archive"]["block_records"][0]["members"][0]["blake3"],
            Blake3Of(noise));
  ASSERT_OK_AND_ASSIGN(Surveyed small, Survey({outer}, {.spool = 2'000'000}));
  const Json &limited = small.blocks[0]["members"];
  EXPECT_FALSE(limited[0].contains("archive")) << limited[0];
  EXPECT_EQ(limited[1]["archive"]["reason"], "too large to copy");
  // There is room for the second, of which the first takes nothing.
  ASSERT_OK_AND_ASSIGN(Surveyed enough, Survey({outer}, {.spool = 3'500'000}));
  EXPECT_FALSE(Has(enough.blocks[0]["members"][1]["archive"], "reason"));
  // The first is not counted as one that was looked into.
  ASSERT_OK_AND_ASSIGN(Surveyed few,
                       Survey({outer}, {.members = {.opened = 1}}));
  EXPECT_TRUE(few.blocks[0]["members"][1].contains("archive"));
}

TEST(SurveyStreamTest, SaysThatMoreIsBehindTheEndOfATarArchive) {
  std::vector<TarMember> members = {
      {.name = "a", .contents = std::string(2'000'000, 'a')}};
  std::string bytes = Tar(members);
  ASSERT_OK_AND_ASSIGN(Surveyed alone, Survey({bytes + std::string(9'000, 0)}));
  ASSERT_THAT(alone.blocks, SizeIs(1));
  EXPECT_FALSE(alone.blocks[0].contains("bytes_after_end"));
  ASSERT_OK_AND_ASSIGN(Surveyed two, Survey({bytes + bytes}));
  ASSERT_THAT(two.blocks, SizeIs(1));
  EXPECT_GT(two.blocks[0]["bytes_after_end"], 2'000'000);
  EXPECT_LT(two.blocks[0]["bytes_after_end"], 2'000'200);
}

TEST(SurveyStreamTest, LooksIntoArchivesInsideOthers) {
  std::vector<TarMember> tar = {{.name = "text", .contents = "in a tar"}};
  std::vector<RarredFile> rar = {{.name = "a.tar", .contents = Tar(tar)}};
  std::vector<ZippedFile> zip = {{.name = "a.rar", .contents = Rar(rar, 5)}};
  std::vector<TarMember> outer = {
      {.name = "a.zip", .contents = Zip(zip, ZipProgram::kInfoZip)}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({Tar(outer)}));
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
std::vector<ZippedFile> ZippedVolumes(int format) {
  std::string text(2'500, 'a');
  std::vector<RarredFile> one = {{.name = "a", .contents = text}};
  std::vector<RarredFile> two = {{.name = "b", .contents = text + "b"}};
  std::vector<std::string> parts = RarVolumes(one, format, 1'000);
  std::vector<std::string> old_parts = RarVolumes(two, format, 1'000);
  return {{.name = "one.part1.rar", .contents = parts[0]},
          {.name = "one.part2.rar", .contents = parts[1]},
          {.name = "one.part3.rar", .contents = parts[2]},
          {.name = "two.r00", .contents = old_parts[1]},
          {.name = "two.r01", .contents = old_parts[2]},
          {.name = "two.RAR", .contents = old_parts[0]}};
}

TEST_P(SurveyRarTest, JoinsVolumesInsideAnArchive) {
  std::vector<ZippedFile> zipped = ZippedVolumes(GetParam());
  std::vector<TarMember> tarred;
  for (const ZippedFile &member : zipped) {
    tarred.push_back({.name = member.name, .contents = member.contents});
  }
  for (const std::string &bytes :
       {Zip(zipped, ZipProgram::kInfoZip), Tar(tarred)}) {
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
  std::vector<RarredFile> rar = {{.name = "a.7z", .contents = packed}};
  std::vector<ZippedFile> zipped;
  for (const std::string &volume : RarVolumes(rar, 5, packed.size() * 2 / 3)) {
    zipped.push_back({.name = absl::StrCat("a.part", zipped.size() + 1, ".rar"),
                      .contents = volume});
  }
  std::string zip = Zip(zipped, ZipProgram::kInfoZip, {"-0"});
  ASSERT_OK_AND_ASSIGN(Surveyed small, Survey({zip}, {.memory = 24'000'000}));
  ASSERT_THAT(small.blocks, SizeIs(1));
  // The volumes were unpacked, but not what they hold.
  ASSERT_TRUE(small.blocks[0].contains("volume_sets")) << small.blocks[0];
  EXPECT_THAT(small.blocks[0]["volume_sets"].dump(),
              ::testing::HasSubstr("\"memory\""));
  EXPECT_EQ(small.blocks[0]["retry"], true);
  EXPECT_EQ(small.archive["retry"], true);
  ASSERT_OK_AND_ASSIGN(Surveyed large, Survey({zip}));
  EXPECT_FALSE(Has(large.archive, "retry"));
}

TEST(SurveyStreamTest, KeepsNoMoreVolumesThanTheSpoolHolds) {
  std::string zip = Zip(ZippedVolumes(5), ZipProgram::kInfoZip);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({zip}, {.spool = 4'000}));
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
  std::vector<RarredFile> rar = {
      {.name = "a", .contents = std::string(2'500, 'a')}};
  std::vector<std::string> volumes = RarVolumes(rar, 5, 1'000);
  std::vector<ZippedFile> zipped;
  for (int i = 0; i < 998; ++i) {
    zipped.push_back({.name = absl::StrCat(i), .contents = "x"});
  }
  for (size_t i = 0; i < volumes.size(); ++i) {
    zipped.push_back({.name = absl::StrCat("a.part", i + 1, ".rar"),
                      .contents = volumes[i]});
    // Another file between them does not part them.
    if (i == 0) zipped.push_back({.name = "a.txt", .contents = "x"});
  }
  zipped.push_back({.name = "z", .contents = "x"});
  std::string zip = Zip(zipped, ZipProgram::kInfoZip);
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({zip}));
  ASSERT_THAT(surveyed.blocks, SizeIs(2));
  EXPECT_THAT(surveyed.blocks[0]["streams"], SizeIs(1'002));
  EXPECT_EQ(surveyed.blocks[0]["volume_sets"][0]["volumes"], 3);

  // Records of groups that an earlier version divided otherwise are of no use.
  std::vector<Json> known = surveyed.blocks;
  known[0]["streams"].erase(1'001);
  ASSERT_OK_AND_ASSIGN(Surveyed again, Survey({zip}, {}, known));
  EXPECT_THAT(again.blocks, SizeIs(2));
  EXPECT_EQ(again.archive["content_id"], surveyed.archive["content_id"]);
}

TEST(SurveyStreamTest, TakesArchivesInsideFromTheAllowance) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(900, 'a')}};
  std::string rar = Rar(members, 5);
  std::vector<ZippedFile> zipped = {{.name = "a.rar", .contents = rar},
                                    {.name = "b.rar", .contents = rar}};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey({Zip(zipped, ZipProgram::kInfoZip)},
                              {.members = {.bytes = 1'000}}));
  ASSERT_THAT(surveyed.blocks, SizeIs(Ge(1)));
  const Json &streams = surveyed.blocks[0]["streams"];
  EXPECT_THAT(streams[0]["members"][0]["archive"]["block_records"], SizeIs(1));
  const Json &second = streams[1]["members"][0]["archive"];
  EXPECT_EQ(second["unmeasured_blocks"], 1);
  EXPECT_THAT(second["block_records"], SizeIs(0));
}

TEST(SurveyStreamTest, PassesOverEachFormatWithoutAnAllowance) {
  ASSERT_OK_AND_ASSIGN(std::string packed, TestFile("ppmd.7z"));
  std::vector<RarredFile> rarred = {{.name = "a", .contents = "text"}};
  std::vector<ZippedFile> zipped = {{.name = "a", .contents = "text"}};
  std::vector<TarMember> tarred = {{.name = "a", .contents = "text"}};
  std::string tar = Tar(tarred);
  std::vector<TarMember> outer = {
      {.name = "a.7z", .contents = std::move(packed)},
      {.name = "a.rar", .contents = Rar(rarred, 5)},
      {.name = "a.zip", .contents = Zip(zipped, ZipProgram::kInfoZip)},
      {.name = "a.tar", .contents = tar},
      {.name = "a.tar.gz", .contents = Compressed(tar, "gzip")}};
  // Either of the two can be used up.
  for (const MemberAllowance &none :
       {MemberAllowance{.blocks = 0}, MemberAllowance{.bytes = 0}}) {
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                         Survey({Tar(outer)}, {.members = none}));
    ASSERT_THAT(surveyed.blocks, SizeIs(1));
    const Json &members = surveyed.blocks[0]["members"];
    ASSERT_THAT(members, SizeIs(5));
    for (const Json &member : members) {
      const Json &archive = member["archive"];
      SCOPED_TRACE(archive.dump());
      EXPECT_FALSE(archive.contains("content_id"));
      if (archive["format"] == "zip") {
        EXPECT_EQ(archive["block_records"][0]["unmeasured_blocks"], 1);
        continue;
      }
      EXPECT_EQ(archive["unmeasured_blocks"], archive["blocks"]);
      EXPECT_THAT(archive["block_records"], SizeIs(0));
      // What it holds is not known, and so not taken for headers.
      if (archive["format"] == "tar") EXPECT_EQ(archive["header_bytes"], 0);
    }
  }
}

TEST(SurveyStreamTest, TellsOtherFilesFromArchives) {
  ASSERT_OK_AND_ASSIGN(Surveyed text, Survey({"no archive at all"}));
  EXPECT_EQ(text.archive["reason"], "not a 7z, zip, rar or tar archive");
  ASSERT_OK_AND_ASSIGN(Surveyed split, Survey({"PK\x03\x04", "more"}));
  EXPECT_EQ(split.archive["reason"], "unsupported");
  std::vector<RarredFile> members = {{.name = "a", .contents = "a"}};
  ASSERT_OK_AND_ASSIGN(Surveyed encrypted,
                       Survey({Rar(members, 5, {"-hpsecret"})}));
  EXPECT_EQ(encrypted.archive["reason"], "encrypted header");
}

}  // namespace
}  // namespace refold
