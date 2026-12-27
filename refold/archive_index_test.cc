// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_index.h"

#include <cstddef>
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
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/sdk.h"
#include "refold/store.h"
#include "refold/testonly/fake_zip.h"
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
    ASSERT_THAT(store->Commit(plan.conversions), IsOk());
    for (const std::string &content : contents) {
      ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> made,
                           store->Get(Id(content)));
      ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*made));
      EXPECT_TRUE(text == content);
    }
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
  FakeZip zip = {.members = {{.name = "a", .contents = long_text},
                             {.name = "b", .contents = "stored", .level = {}},
                             {.name = "again", .contents = long_text},
                             {.name = "empty", .contents = ""},
                             {.name = "directory/", .contents = ""}}};
  ASSERT_NO_FATAL_FAILURE(AddBytes("a.zip", zip.Bytes()));
  EXPECT_THAT(index_->archives()[0].problems, IsEmpty());
  Make({long_text, "stored"}, 2);
  EXPECT_FALSE(index_->Has(Id("")));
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
       {"encrypted.zip", "encrypted.7z", "encrypted_header.7z", "bzip2.7z",
        "test_read_format_rar_ppmd_lzss_conversion.rar"}) {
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
    bytes = FakeZip{.members = {{.name = "a", .contents = bytes}}}.Bytes();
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
