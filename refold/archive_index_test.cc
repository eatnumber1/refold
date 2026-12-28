// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_index.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/rar_archive.h"
#include "refold/sdk.h"
#include "refold/store.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar3_files.h"
#include "refold/testonly/rar5_encoder.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

class ArchiveIndexTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "index"));
    index_ = std::make_unique<ArchiveIndex>(root_);
  }

  static std::string Text(std::string_view name) {
    absl::StatusOr<std::string> text =
        bedrock::ReadFileToString(TestFilePath(name));
    EXPECT_THAT(text, IsOk());
    return text.value_or("");
  }
  void Add(std::string_view name) { AddBytes(name, Text(name)); }
  void AddBytes(std::string_view name, std::string_view bytes) {
    ASSERT_THAT(index_->Add(std::string(name), InMemory(bytes)), IsOk());
  }
  static ObjectId Id(std::string_view bytes) {
    absl::StatusOr<ObjectId> id = IdOf(*InMemory(bytes));
    EXPECT_THAT(id, IsOk());
    return id.value_or(ObjectId());
  }

  absl::StatusOr<ArchiveIndex::Plan> PlanOf(
      const absl::flat_hash_set<ObjectId> &wanted) {
    return index_->PlanOf(wanted, [](const ArchiveIndex::IdSet &) {
      return ArchiveIndex::IdSet();
    });
  }

  std::vector<size_t> ArchivesFor(const ObjectId &id) {
    absl::StatusOr<ArchiveIndex::Plan> plan = PlanOf({id});
    EXPECT_THAT(plan, IsOk());
    return plan.ok() ? plan->archives : std::vector<size_t>();
  }

  // Has a new store make `contents` as the index says, and compares them.
  void Make(const std::vector<std::string> &contents, size_t expected_recipes) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(absl::StrCat(root_, "/store", ++stores_),
                                     AllFunctions(root_)));
    absl::flat_hash_set<ObjectId> wanted;
    for (const std::string &content : contents) {
      ASSERT_TRUE(index_->Has(Id(content))) << content.size();
      wanted.insert(Id(content));
    }
    ASSERT_OK_AND_ASSIGN(ArchiveIndex::Plan plan, PlanOf(wanted));
    EXPECT_THAT(plan.conversions, SizeIs(expected_recipes));
    for (size_t archive : plan.archives) {
      ASSERT_THAT(store->Put(*index_->archives()[archive].bytes), IsOk());
    }
    for (const std::shared_ptr<const Bytes> &bytes : plan.kept) {
      ASSERT_THAT(store->Put(*bytes), IsOk());
    }
    ASSERT_THAT(store->Commit(plan.conversions), IsOk());
    for (const std::string &content : contents) {
      ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> made,
                           store->Get(Id(content)));
      ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*made));
      EXPECT_TRUE(text == content);
    }
  }

  // The same of all that it knows, which the ids say to be right.
  void MakeAll(size_t expected_recipes) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(absl::StrCat(root_, "/store", ++stores_),
                                     AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(
        ArchiveIndex::Plan plan,
        PlanOf({index_->objects().begin(), index_->objects().end()}));
    EXPECT_THAT(plan.conversions, SizeIs(expected_recipes));
    for (size_t archive : plan.archives) {
      ASSERT_THAT(store->Put(*index_->archives()[archive].bytes), IsOk());
    }
    for (const std::shared_ptr<const Bytes> &bytes : plan.kept) {
      ASSERT_THAT(store->Put(*bytes), IsOk());
    }
    EXPECT_THAT(store->Commit(plan.conversions), IsOk());
  }

  std::string root_;
  int stores_ = 0;
  std::unique_ptr<ArchiveIndex> index_;
};

TEST_F(ArchiveIndexTest, FindsTheFilesOfASolidBlock) {
  ASSERT_NO_FATAL_FAILURE(Add("lzma.7z"));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  // The block, and a slice of it for each.
  Make({Text("noise.bin"), Text("text.txt")}, 3);
  Make({Text("text.txt")}, 2);
  EXPECT_FALSE(index_->Has(Id("another")));
  EXPECT_THAT(index_->WhyMissing(*InMemory("another")),
              IsOkAndHolds("no archive has it"));
}

TEST_F(ArchiveIndexTest, FindsStoredFilesWithoutUnpackingABlock) {
  ASSERT_NO_FATAL_FAILURE(Add("copy.7z"));
  Make({Text("noise.bin")}, 1);
}

TEST_F(ArchiveIndexTest, FindsTheMembersOfAZip) {
  std::string long_text(100'000, 'x');
  // Info-ZIP and 7-Zip store what Deflate makes no smaller.
  std::vector<ZippedFile> members = {{.name = "a", .contents = long_text},
                                     {.name = "b", .contents = "stored"},
                                     {.name = "again", .contents = long_text},
                                     {.name = "empty"},
                                     {.name = "directory/"}};
  for (ZipProgram program :
       {ZipProgram::kInfoZip, ZipProgram::k7Zip, ZipProgram::kTorrentZip}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", Zip(members, program)));
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
    Make({long_text, "stored"}, 2);
    EXPECT_FALSE(index_->Has(Id("")));
  }
}

TEST_F(ArchiveIndexTest, LongBlocksGetCheckpoints) {
  constexpr CheckpointSpacing kSpacing = {.bytes = 100'000};
  // Noise of 200,000 bytes, and then text of 500,000 in the same block.
  for (std::string_view name : {"lzma.7z", "lzma2.7z"}) {
    index_ = std::make_unique<ArchiveIndex>(root_, kSpacing);
    ASSERT_NO_FATAL_FAILURE(Add(name));
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
    // The checkpoints, the block, and a slice of it for each.
    Make({Text("noise.bin"), Text("text.txt")}, 4);
    ASSERT_OK_AND_ASSIGN(ArchiveIndex::Plan plan,
                         PlanOf({Id(Text("text.txt"))}));
    EXPECT_THAT(plan.archives, ElementsAre(0));
    EXPECT_THAT(plan.kept, SizeIs(1));
    EXPECT_EQ(plan.conversions[1].recipe.version, 2);
    // Known already, so not made again.
    ASSERT_NO_FATAL_FAILURE(AddBytes("again.7z", Text(name) + "x"));
    Make({Text("noise.bin"), Text("text.txt")}, 4);
  }
  // One that is slow to unpack, and one of which only the attempt shows that it
  // is not slow enough.
  for (auto [seconds, recipes] : {std::pair(0.03, 4), std::pair(0.1, 3)}) {
    index_ = std::make_unique<ArchiveIndex>(
        root_, CheckpointSpacing{.bytes = 1'000'000, .seconds = seconds});
    ASSERT_NO_FATAL_FAILURE(Add("ppmd.7z"));
    ASSERT_NO_FATAL_FAILURE(Add("lzma.7z"));
    Make({Text("noise.bin"), Text("text.txt")}, static_cast<size_t>(recipes));
  }
  // A member of a zip, one too short to need any, and an archive in an archive.
  std::string text = Text("text.txt");
  std::vector<ZippedFile> members = {
      {.name = "a", .contents = text},
      {.name = "b", .contents = std::string(kSpacing.bytes, 'b')}};
  index_ = std::make_unique<ArchiveIndex>(root_, kSpacing);
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", Zip(members, ZipProgram::k7Zip)));
  Make({text, std::string(kSpacing.bytes, 'b')}, 3);
  index_ = std::make_unique<ArchiveIndex>(root_, kSpacing);
  ASSERT_NO_FATAL_FAILURE(Add("nested.7z"));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  // One slice for the archive inside, and one of it.
  Make({Text("noise.bin")}, 4);
}

// Each packed otherwise by rar itself.
TEST_F(ArchiveIndexTest, UnpacksWhatRarMakesOfRar5) {
  std::vector<RarredFile> files = {{.name = "a", .contents = Text("noise.bin")},
                                   {.name = "b", .contents = Text("text.txt")},
                                   {.name = "c", .contents = Text("code.bin")},
                                   {.name = "d", .contents = Text("text.txt")}};
  // Filters are for tables of numbers.
  std::string table;
  for (uint32_t i = 0; i < 30'000; ++i)
    absl::StrAppend(&table, LittleEndian(i, 4));
  files.push_back({.name = "e", .contents = table});
  files[3].contents.insert(1'000, "xyz");
  for (const std::vector<std::string> &switches :
       std::vector<std::vector<std::string>>{{"-s", "-m1"},
                                             {"-s", "-m3", "-md128k"},
                                             {"-s", "-m5", "-md128m"},
                                             {"-m5", "-mcd+", "-mce+"}}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", Rar(files, 5, switches)));
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
    for (const RarredFile &file : files) {
      EXPECT_TRUE(index_->Has(Id(file.contents))) << file.name;
    }
    MakeAll(index_->objects().size() - 1);
  }
}

TEST_F(ArchiveIndexTest, SaysWhichRar5MembersItCannotUnpack) {
  std::string packed = "not read";
  FakeRarMember rar7 = {.name = "a",
                        .contents = "contents",
                        .packed = packed,
                        .method = 3,
                        .version = 70};
  // 2 GiB, which it says to have contents enough for.
  FakeRarMember large = {.name = "a",
                         .contents = "contents",
                         .packed = packed,
                         .method = 3,
                         .dictionary_bits = 14,
                         .size = uint64_t{3} << 30};
  for (const auto &[member, problem] :
       {std::pair(rar7, "A method of RAR 7"),
        std::pair(large, "Its dictionary is too large")}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    FakeRar rar = {.format = 5, .members = {member}};
    ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", rar.Bytes()));
    EXPECT_THAT(index_->archives()[0].problems,
                ElementsAre(HasSubstr(problem)));
  }
}

TEST_F(ArchiveIndexTest, LongBlocksOfRar5GetCheckpoints) {
  std::vector<RarredFile> files = {{.name = "a", .contents = Text("noise.bin")},
                                   {.name = "b", .contents = Text("text.txt")}};
  index_ = std::make_unique<ArchiveIndex>(root_,
                                          CheckpointSpacing{.bytes = 100'000});
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", Rar(files, 5, {"-s", "-m3"})));
  Make({files[0].contents, files[1].contents}, 4);
}

TEST_F(ArchiveIndexTest, LongBlocksOfRar4GetCheckpoints) {
  std::vector<RarredFile> files = {{.name = "a", .contents = Text("noise.bin")},
                                   {.name = "b", .contents = Text("text.txt")}};
  std::string archive = Rar(files, 4, {"-s", "-m3"});
  index_ = std::make_unique<ArchiveIndex>(root_,
                                          CheckpointSpacing{.bytes = 100'000});
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", archive));
  Make({files[0].contents, files[1].contents}, 4);
  // One that has it as a member, of which there are checkpoints too.
  files = {{.name = "before", .contents = Text("text.txt")},
           {.name = "a.rar", .contents = archive}};
  index_ = std::make_unique<ArchiveIndex>(root_,
                                          CheckpointSpacing{.bytes = 100'000});
  ASSERT_NO_FATAL_FAILURE(AddBytes("b.rar", Rar(files, 4, {"-s", "-m3"})));
  Make({Text("noise.bin")}, 6);
}

TEST_F(ArchiveIndexTest, OnlyBlocksThatAreMadeGetCheckpoints) {
  index_ = std::make_unique<ArchiveIndex>(root_,
                                          CheckpointSpacing{.bytes = 100'000});
  ASSERT_NO_FATAL_FAILURE(Add("lzma.7z"));
  ASSERT_NO_FATAL_FAILURE(Add("deflate64.7z"));
  ObjectId text = Id(Text("text.txt"));
  ASSERT_OK_AND_ASSIGN(ArchiveIndex::Plan plan, PlanOf({text}));
  EXPECT_THAT(plan.kept, SizeIs(1));
  // The store has the block.
  ObjectId block = plan.conversions.back().recipe.inputs.at(0);
  ASSERT_OK_AND_ASSIGN(plan,
                       index_->PlanOf({text}, [&](const ArchiveIndex::IdSet &) {
                         return ArchiveIndex::IdSet({block});
                       }));
  EXPECT_THAT(plan.kept, IsEmpty());
  EXPECT_THAT(plan.conversions, SizeIs(1));
}

TEST_F(ArchiveIndexTest, FindsWhatIsInArchivesInArchives) {
  ASSERT_NO_FATAL_FAILURE(Add("nested_twice.7z"));
  ASSERT_NO_FATAL_FAILURE(Add("deep.7z"));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  EXPECT_THAT(index_->archives()[1].problems, IsEmpty());
  Make({Text("noise.bin"), Text("copy.7z")}, 5);
  index_ = std::make_unique<ArchiveIndex>(root_);
  ASSERT_NO_FATAL_FAILURE(Add("deep.7z"));
  Make({Text("text.txt")}, 10);
}

TEST_F(ArchiveIndexTest, AnArchiveThatIsAlsoInAnotherIsReadOnce) {
  ASSERT_NO_FATAL_FAILURE(Add("nested.7z"));
  ASSERT_NO_FATAL_FAILURE(Add("copy.7z"));
  ObjectId noise = Id(Text("noise.bin"));
  EXPECT_EQ(index_->ArchiveOf(noise), 0);
  EXPECT_THAT(ArchivesFor(noise), ElementsAre(0));
  // In the other order the inner one is there itself.
  index_ = std::make_unique<ArchiveIndex>(root_);
  ASSERT_NO_FATAL_FAILURE(Add("copy.7z"));
  ASSERT_NO_FATAL_FAILURE(Add("nested.7z"));
  EXPECT_THAT(ArchivesFor(noise), ElementsAre(0));
  Make({Text("noise.bin"), Text("text.txt")}, 3);
}

TEST_F(ArchiveIndexTest, UsesADamagedBlockUpToTheDamage) {
  std::string archive = Text("lzma.7z");
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*InMemory(archive)));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  archive[block.inputs[0].offset + block.packed_size * 9 / 10] ^= 1;
  ASSERT_NO_FATAL_FAILURE(AddBytes("damaged.7z", archive));
  EXPECT_THAT(index_->archives()[0].problems, SizeIs(1));
  // What can be unpacked is just this one.
  Make({Text("noise.bin")}, 1);
  EXPECT_FALSE(index_->Has(Id(Text("text.txt"))));
  EXPECT_THAT(index_->WhyMissing(*InMemory(Text("text.txt"))),
              IsOkAndHolds(AllOf(HasSubstr("damaged.7z has it but"),
                                 HasSubstr("block 0"))));
  // Of the same size, but another file.
  std::string other(Text("text.txt").size(), 'x');
  EXPECT_THAT(index_->WhyMissing(*InMemory(other)),
              IsOkAndHolds("no archive has it"));
}

TEST_F(ArchiveIndexTest, UsesTheOtherMembersOfADamagedZip) {
  // Made here, because no program writes these faults.
  FakeZip zip = {
      .members = {
          {.name = "a", .contents = std::string(1000, 'a')},
          {.name = "b", .contents = "bbbb", .crc32 = 1},
          {.name = "c", .contents = std::string(1000, 'c')},
          {.name = "d", .contents = std::string(1000, 'd'), .method = 99}}};
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", zip.Bytes()));
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(AllOf(HasSubstr("member 1"), HasSubstr("CRC-32")),
                          HasSubstr("member 3")));
  Make({std::string(1000, 'a'), std::string(1000, 'c'), "bbbb"}, 3);
}

TEST_F(ArchiveIndexTest, SaysWhatItCannotUnpack) {
  for (std::string_view name :
       {"encrypted.zip", "encrypted.7z", "encrypted_header.7z", "bzip2.7z"}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(Add(name));
    EXPECT_THAT(index_->archives()[0].problems, SizeIs(1)) << name;
    EXPECT_FALSE(index_->Has(Id(Text("text.txt")))) << name;
  }
  // Cut in the middle.
  std::string cut = Text("lzma.7z");
  ASSERT_NO_FATAL_FAILURE(
      AddBytes("cut.7z", std::string_view(cut).substr(0, cut.size() / 2)));
  EXPECT_THAT(index_->archives().back().problems, SizeIs(1));
}

// Both formats.
class RarIndexTest : public ArchiveIndexTest,
                     public testing::WithParamInterface<int> {};
INSTANTIATE_TEST_SUITE_P(Formats, RarIndexTest, testing::Values(4, 5));

TEST_P(RarIndexTest, FindsStoredFilesInVolumes) {
  std::string long_text = absl::StrCat(std::string(2500, 'x'), "the end");
  std::vector<RarredFile> members = {{.name = "a", .contents = "short"},
                                     {.name = "directory/"},
                                     {.name = "empty"},
                                     {.name = "b", .contents = long_text},
                                     {.name = "c", .contents = "the last"}};
  std::vector<std::string> volumes = RarVolumes(members, GetParam(), 1000);
  ASSERT_THAT(volumes, SizeIs(3));
  // In any order, and with another archive between them.
  for (size_t i : std::array<size_t, 3>{2, 0, 1}) {
    ASSERT_NO_FATAL_FAILURE(
        AddBytes(absl::StrCat("d/x.part", i + 1, ".rar"), volumes[i]));
    std::vector<RarredFile> other = {
        {.name = "e", .contents = absl::StrCat("e", i)}};
    ASSERT_NO_FATAL_FAILURE(
        AddBytes(absl::StrCat("e", i, ".rar"), Rar(other, GetParam())));
  }
  index_->ReadVolumes();
  for (const ArchiveIndex::Archive &archive : index_->archives()) {
    EXPECT_THAT(archive.problems, IsEmpty());
  }
  Make({"short", long_text, "the last", "e0", "e1", "e2"}, 6);
  // Only the volumes that have some of it are needed.
  EXPECT_THAT(ArchivesFor(Id("short")), ElementsAre(2));
  EXPECT_THAT(ArchivesFor(Id(long_text)), ElementsAre(0, 2, 4));
  EXPECT_EQ(index_->ArchiveOf(Id(long_text)), 2);
}

TEST_P(RarIndexTest, UsesWhatTheVolumesThatAreThereHave) {
  // One in each volume alone, and one over each two.
  std::vector<std::string> contents = {
      std::string(700, 'a'), std::string(300, 'b'), std::string(500, 'c'),
      std::string(300, 'd'), std::string(500, 'e')};
  std::vector<RarredFile> members;
  for (const std::string &content : contents) {
    members.push_back({.name = content.substr(0, 1), .contents = content});
  }
  std::vector<std::string> volumes = RarVolumes(members, GetParam(), 1000);
  ASSERT_THAT(volumes, SizeIs(3));
  const std::array kHas = {std::vector<size_t>{2, 3, 4},
                           std::vector<size_t>{0, 4},
                           std::vector<size_t>{0, 1, 2}};
  for (size_t missing = 0; missing < volumes.size(); ++missing) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    for (size_t i = 0; i < volumes.size(); ++i) {
      if (i == missing) continue;
      ASSERT_NO_FATAL_FAILURE(
          AddBytes(absl::StrCat("x.part", i + 1, ".rar"), volumes[i]));
    }
    index_->ReadVolumes();
    EXPECT_THAT(index_->archives()[0].problems,
                testing::Contains(HasSubstr("A volume is missing")));
    std::vector<std::string> found;
    for (size_t i : kHas.at(missing)) found.push_back(contents[i]);
    Make(found, found.size());
    EXPECT_EQ(index_->objects().size(), 2 + found.size()) << missing;
  }
}

TEST_P(RarIndexTest, ReadsVolumesThatAreThereTwiceOnce) {
  std::string content(2500, 'x');
  std::vector<RarredFile> members = {{.name = "a", .contents = content}};
  std::vector<std::string> volumes = RarVolumes(members, GetParam(), 1000);
  for (int round = 0; round < 2; ++round) {
    for (size_t i = 0; i < volumes.size(); ++i) {
      ASSERT_NO_FATAL_FAILURE(
          AddBytes(absl::StrCat("x.part", i + 1, ".rar"), volumes[i]));
    }
  }
  index_->ReadVolumes();
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  Make({content}, 1);
}

TEST_P(RarIndexTest, UsesTheVolumesBehindSomeThatDoNotFit) {
  // Two first ones, as from two places, and then the last.
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(3600, 'a')},
      {.name = "e", .contents = "in the last"}};
  std::vector<std::string> with_last = RarVolumes(members, GetParam(), 1200);
  ASSERT_THAT(with_last, SizeIs(4));
  std::vector<RarredFile> other = {
      {.name = "b", .contents = std::string(3600, 'b')}};
  std::string changed = RarVolumes(other, GetParam(), 1200)[0];
  for (const std::string &volume : {with_last[0], changed, with_last[3]}) {
    ASSERT_NO_FATAL_FAILURE(AddBytes("x.part1.rar", volume));
  }
  index_->ReadVolumes();
  EXPECT_THAT(index_->archives()[0].problems, testing::Not(IsEmpty()));
  Make({"in the last"}, 1);
}

TEST_P(RarIndexTest, FindsManyVolumesInAnArchive) {
  // Stored in it, or together in one solid block, they need few open files.
  std::string content(250'000, 'x');
  std::vector<RarredFile> members = {{.name = "a", .contents = content}};
  std::vector<std::string> volumes = RarVolumes(members, GetParam(), 1000);
  ASSERT_THAT(volumes, SizeIs(testing::Ge(250)));
  std::vector<RarredFile> outer;
  std::vector<ZippedFile> zipped;
  for (size_t i = 0; i < volumes.size(); ++i) {
    std::string name = absl::StrCat("x.part", i + 1, ".rar");
    outer.push_back({.name = name, .contents = volumes[i]});
    zipped.push_back({.name = name, .contents = volumes[i]});
  }
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", Rar(outer, GetParam())));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  EXPECT_TRUE(index_->Has(Id(content)));
  // Each compressed alone, they would be as many open files.
  index_ = std::make_unique<ArchiveIndex>(root_);
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", Zip(zipped, ZipProgram::kInfoZip)));
  EXPECT_THAT(index_->archives()[0].problems,
              testing::Contains(HasSubstr("Too many volumes")));
}

TEST_F(ArchiveIndexTest, SurvivesARarArchiveWithoutItsOwnHeader) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(1000, 'a')}};
  std::string archive = Rar(members, 4, {"-m3"});
  // The type of the first block, behind the signature and a CRC-16.
  ASSERT_EQ(archive[9], 0x73);
  archive[9] = 0x75;
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", archive));
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(HasSubstr("damaged")));
}

TEST_P(RarIndexTest, SaysWhatItCannotUnpack) {
  std::string packed(1000, 'd');
  std::vector<RarredFile> members = {
      {.name = "a", .contents = "a", .switches = {"-psecret"}},
      {.name = "b", .contents = "bb"},
      {.name = "c", .contents = "cccc"},
      {.name = "d", .contents = packed, .switches = {"-m3"}},
      {.name = "e", .contents = "eeeeee"}};
  std::string archive = Rar(members, GetParam());
  InvertRarredFile(2, archive);
  InvertRarredFile(3, archive);
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", archive));
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(AllOf(HasSubstr("member 0"), HasSubstr("encrypted")),
                          AllOf(HasSubstr("member 2"), HasSubstr("CRC-32")),
                          HasSubstr("member 3")));
  Make({"bb", "\x9C\x9C\x9C\x9C", "eeeeee"}, 3);
  EXPECT_FALSE(index_->Has(Id(packed)));
}

TEST_F(ArchiveIndexTest, UnpacksRarArchives) {
  struct Case {
    std::vector<std::string> volumes;
    // How many it makes: the files, which the archives have the CRC-32 of, and
    // those of a solid block together.
    size_t objects;
  };
  std::vector<std::string> many;
  std::vector<std::string> solid;
  for (int i = 1; i <= 6; ++i) {
    many.push_back(
        absl::StrCat("test_rar_multivolume_multiple_files.part", i, ".rar"));
  }
  for (int i = 1; i <= 4; ++i) {
    solid.push_back(absl::StrCat(
        "test_read_format_rar5_multiarchive_solid.part0", i, ".rar"));
  }
  for (const Case &one : std::vector<Case>{
           {{"test_read_format_rar5_arm.rar"}, 1},
           {{"test_read_format_rar5_compressed.rar"}, 1},
           {{"test_read_format_rar5_multiple_files_solid.rar"}, 5},
           {{"test_read_format_rar_compress_best.rar"}, 3},
           // So long that it has checkpoints.
           {{"test_read_format_rar_ppmd_lzss_conversion.rar"}, 2},
           {many, 1},
           {solid, 10}}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    for (const std::string &name : one.volumes) {
      ASSERT_NO_FATAL_FAILURE(Add(name));
    }
    index_->ReadVolumes();
    for (const ArchiveIndex::Archive &archive : index_->archives()) {
      EXPECT_THAT(archive.problems, IsEmpty()) << archive.name;
    }
    MakeAll(one.objects);
  }
}

TEST_F(ArchiveIndexTest, UnpacksRar4Archives) {
  // With codes and filters at random that rar itself writes seldom or never.
  // libarchive fails on most of these, and on all that are solid.
  constexpr uint32_t kArchives = 4;
  for (uint32_t seed = 0; seed < kArchives; ++seed) {
    std::vector<Rar3File> files = RandomRar3Files(seed);
    FakeRar rar = {.format = 4, .solid = true};
    std::vector<std::string> contents;
    size_t packed = 0;
    for (const Rar3File &file : files) {
      rar.members.push_back({.name = absl::StrCat(contents.size()),
                             .contents = file.contents,
                             .packed = file.packed,
                             .method = 3,
                             .solid = file.solid});
      packed += file.packed.size();
      if (!file.contents.empty()) contents.push_back(file.contents);
      // Between two that belong together.
      std::string stored = absl::StrCat("stored ", contents.size());
      rar.members.push_back({.name = "s", .contents = stored});
      packed += stored.size();
      contents.push_back(stored);
    }
    index_ = std::make_unique<ArchiveIndex>(root_);
    std::vector<std::string> volumes = rar.Volumes(packed / 3 + 1);
    ASSERT_THAT(volumes, SizeIs(3));
    for (size_t i = 0; i < volumes.size(); ++i) {
      ASSERT_NO_FATAL_FAILURE(
          AddBytes(absl::StrCat("x.part", i + 1, ".rar"), volumes[i]));
    }
    index_->ReadVolumes();
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty()) << seed;
    for (const std::string &content : contents) {
      EXPECT_TRUE(index_->Has(Id(content))) << seed << " " << content.size();
    }
    MakeAll(index_->objects().size() - volumes.size());
  }
}

// The files as RAR packs them, all in one solid block, for archives that rar
// does not write.
template <typename Encoder>
std::vector<FakeRarMember> PackedWith(
    Encoder &&encoder, const std::vector<std::string> &contents) {
  std::vector<FakeRarMember> members;
  for (const std::string &content : contents) {
    bool solid = !members.empty();
    encoder.Begin(solid);
    encoder.Add({.contents = content});
    members.push_back(
        {.name = absl::StrCat("x.part", members.size() + 1, ".rar"),
         .contents = content,
         .packed = encoder.End(),
         .method = 3,
         .solid = solid});
  }
  return members;
}

std::vector<FakeRarMember> Packed(const std::vector<std::string> &contents,
                                  int format = 4) {
  constexpr size_t kWindow = size_t{128} << 10;
  return format == 5 ? PackedWith(Rar5Encoder(/*seed=*/1, kWindow), contents)
                     : PackedWith(Rar3Encoder(/*seed=*/1), contents);
}

TEST_F(ArchiveIndexTest, FindsManyVolumesInASolidBlock) {
  std::string content(250'000, 'x');
  std::vector<RarredFile> members = {{.name = "a", .contents = content}};
  std::vector<std::string> volumes = RarVolumes(members, 4, 1000);
  ASSERT_THAT(volumes, SizeIs(testing::Ge(250)));
  std::vector<RarredFile> outer;
  for (size_t i = 0; i < volumes.size(); ++i) {
    outer.push_back({.name = absl::StrCat("x.part", i + 1, ".rar"),
                     .contents = volumes[i]});
  }
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", Rar(outer, 4, {"-m3", "-s"})));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  EXPECT_TRUE(index_->Has(Id(content)));
}

// rar encrypts no member in the middle of a solid block alone, and writes no
// wrong size.
TEST_F(ArchiveIndexTest, GoesOnBehindAStoredMemberThatItCannotUse) {
  std::vector<std::string> contents = {
      std::string(100, 'a'), std::string(200, 'b'), std::string(300, 'c')};
  for (int format : {4, 5}) {
    FakeRar rar = {
        .format = format, .members = Packed(contents, format), .solid = true};
    rar.members.insert(rar.members.begin() + 1,
                       {{.name = "s", .contents = "secret", .encrypted = true},
                        {.name = "directory", .directory = true},
                        {.name = "t", .contents = "abcdef", .size = 9}});
    rar.members.push_back({.name = "u", .contents = "ghijkl", .size = 8});
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", rar.Bytes()));
    EXPECT_THAT(index_->archives()[0].problems,
                ElementsAre(HasSubstr("member 1: PERMISSION_DENIED"),
                            HasSubstr("member 3: DATA_LOSS"),
                            HasSubstr("member 6: DATA_LOSS")));
    for (const std::string &content : contents) {
      EXPECT_TRUE(index_->Has(Id(content))) << content[0];
    }
  }
}

// Those before are found. No proof: it is about an archive of so many files.
TEST_F(ArchiveIndexTest, FindsNoMoreFilesOfABlockThanOneRecipeCanHave) {
  for (int format : {4, 5}) {
    std::vector<std::string> contents(kMostGatheredParts, "a");
    contents.front() = "first";
    contents.back() = "last";
    FakeRar rar = {
        .format = format, .members = Packed(contents, format), .solid = true};
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", rar.Bytes()));
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
    EXPECT_TRUE(index_->Has(Id("last")));

    contents.insert(contents.end() - 1, "one more");
    rar.members = Packed(contents, format);
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(AddBytes("b.rar", rar.Bytes()));
    EXPECT_THAT(index_->archives()[0].problems,
                ElementsAre(HasSubstr("Too many files")));
    EXPECT_TRUE(index_->Has(Id("one more")));
    EXPECT_FALSE(index_->Has(Id("last")));
  }
}

// Rar 6.20 does not write the method of RAR 2.
TEST_F(ArchiveIndexTest, SaysThatAMethodOfRar2IsUnknown) {
  FakeRar rar = {.format = 4, .members = Packed({"abc"})};
  rar.members[0].version = 20;
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", rar.Bytes()));
  EXPECT_THAT(index_->archives()[0].problems, ElementsAre(HasSubstr("RAR 2")));
}

TEST_F(ArchiveIndexTest, NeedsTheVolumeThatASolidBlockBeginsIn) {
  // So many bytes that cannot be packed that the second volume begins with the
  // second member.
  std::string noise;
  for (uint32_t state = 1; noise.size() < 850;) {
    // Knuth's linear congruential generator.
    state = state * 1'664'525 + 1'013'904'223;
    noise.push_back(static_cast<char>(state >> 24));
  }
  std::vector<RarredFile> members = {{.name = "a", .contents = noise},
                                     {.name = "b", .contents = "bbb"},
                                     {.name = "c", .contents = "ccc"}};
  std::vector<std::string> volumes =
      RarVolumes(members, 4, 1000, {"-m3", "-s"});
  ASSERT_THAT(volumes, SizeIs(2));
  ASSERT_OK_AND_ASSIGN(RarArchive second, ReadRarVolume(*InMemory(volumes[1])));
  ASSERT_EQ(second.members.at(0).name, "b");
  ASSERT_TRUE(second.members.at(0).solid);
  for (size_t i = 1; i < volumes.size(); ++i) {
    ASSERT_NO_FATAL_FAILURE(
        AddBytes(absl::StrCat("x.part", i + 1, ".rar"), volumes[i]));
  }
  index_->ReadVolumes();
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(HasSubstr("A volume before it is missing"),
                          HasSubstr("A volume is missing")));
  EXPECT_FALSE(index_->Has(Id("bbb")));
  EXPECT_THAT(index_->WhyMissing(*InMemory("bbb")),
              IsOkAndHolds(HasSubstr("has it but cannot be read")));
}

TEST_F(ArchiveIndexTest, UsesADamagedRarArchiveUpToTheDamage) {
  std::string_view name = "test_read_format_rar5_multiple_files_solid.rar";
  ASSERT_NO_FATAL_FAILURE(Add(name));
  // Behind the block, which comes first.
  std::vector<ObjectId> files(index_->objects().begin() + 2,
                              index_->objects().end());
  ASSERT_THAT(files, SizeIs(4));
  std::string archive = Text(name);
  ASSERT_OK_AND_ASSIGN(RarArchive read, ReadRarVolume(*InMemory(archive)));
  const RarMember::Part &last = read.members.back().parts.at(0);
  archive[last.offset + last.size / 2] ^= 1;
  index_ = std::make_unique<ArchiveIndex>(root_);
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.rar", archive));
  EXPECT_THAT(index_->archives()[0].problems, testing::Not(IsEmpty()));
  EXPECT_TRUE(index_->Has(files.front()));
  EXPECT_FALSE(index_->Has(files.back()));
  MakeAll(index_->objects().size() - 1);
}

TEST_F(ArchiveIndexTest, FindsVolumesInAnArchive) {
  // The volumes lie in one block, or each in its own.
  for (std::string_view name : {"rar_volumes.7z", "rar_volumes_apart.7z"}) {
    index_ = std::make_unique<ArchiveIndex>(root_);
    ASSERT_NO_FATAL_FAILURE(Add(name));
    EXPECT_THAT(index_->archives()[0].problems, IsEmpty()) << name;
    size_t before = index_->objects().size();
    MakeAll(before - 1);
    // What is in them is known already.
    for (int i = 1; i <= 4; ++i) {
      ASSERT_NO_FATAL_FAILURE(Add(absl::StrCat(
          "test_read_format_rar5_multiarchive_solid.part0", i, ".rar")));
    }
    index_->ReadVolumes();
    EXPECT_EQ(index_->objects().size(), before);
  }
}

TEST_F(ArchiveIndexTest, SurvivesACoderWithoutAnInput) {
  using namespace std::string_view_literals;
  // One block of 3 bytes by one coder, Copy, with 0 inputs and 1 output, and
  // the CRC-32 of its one file (7-Zip's DOC/7zFormat.txt).
  std::string_view header =
      "\1\4\6\0\1\x09\3\0\7\x0B\1\0\1\x11\0\0\1\x0C\3\x0A\1\1\2\3\4\0\0"
      "\5\1\x11\5\0a\0\0\0\0\0"sv;
  auto crc_of = [](std::string_view bytes) {
    Crc32 crc32;
    crc32.Update(bedrock::BlobOf(bytes));
    return LittleEndian(crc32.value(), 4);
  };
  std::string start = absl::StrCat(
      LittleEndian(3, 8), LittleEndian(header.size(), 8), crc_of(header));
  AddBytes("a.7z", absl::StrCat("7z\xBC\xAF\x27\x1C\0\4"sv, crc_of(start),
                                start, "abc", header));
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(HasSubstr("0 input streams")));
}

TEST_F(ArchiveIndexTest, ReadsAnArchiveThatOnlyLiesInABlock) {
  // One that was cut in two, whose parts lie in one block. The block is it.
  std::string inner = Text("copy.7z");
  ASSERT_NO_FATAL_FAILURE(Add("halves.7z"));
  ASSERT_TRUE(index_->Has(Id(inner)));
  EXPECT_FALSE(index_->Has(Id(Text("noise.bin"))));
  ASSERT_NO_FATAL_FAILURE(AddBytes("copy.7z", inner));
  ObjectId noise = Id(Text("noise.bin"));
  ASSERT_TRUE(index_->Has(noise));
  // It is the first archive that is stored for it.
  EXPECT_EQ(index_->ArchiveOf(noise), 0);
  EXPECT_THAT(ArchivesFor(noise), ElementsAre(0));
  Make({Text("noise.bin")}, 2);
}

TEST_F(ArchiveIndexTest, StopsAtArchivesInArchivesWithoutEnd) {
  std::string content = "at the bottom";
  std::string bytes = content;
  for (int i = 0; i < 20; ++i) {
    std::vector<ZippedFile> members = {{.name = "a", .contents = bytes}};
    bytes = Zip(members, ZipProgram::kInfoZip);
  }
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", bytes));
  EXPECT_THAT(index_->archives()[0].problems,
              ElementsAre(HasSubstr("Too many archives")));
  EXPECT_FALSE(index_->Has(Id(content)));
}

TEST_F(ArchiveIndexTest, KnowsAnArchiveByItsFirstBytes) {
  for (std::string_view name : {"copy.7z", "lzma.zip"}) {
    EXPECT_THAT(ArchiveIndex::IsArchive(*InMemory(Text(name))),
                IsOkAndHolds(true));
  }
  for (std::string_view text : {"", "7z", "some text"}) {
    EXPECT_THAT(ArchiveIndex::IsArchive(*InMemory(text)), IsOkAndHolds(false));
  }
}

}  // namespace
}  // namespace refold
