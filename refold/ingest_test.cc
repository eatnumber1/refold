// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ingest.h"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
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
using ::testing::Field;
using ::testing::IsEmpty;

class IngestTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "ingest"));
    for (std::string_view name : {"tree", "tree/a", "archives", "archives/a"}) {
      ASSERT_THAT(bedrock::MakeDirectory(absl::StrCat(root_, "/", name)),
                  IsOk());
    }
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  static std::string Text(std::string_view name) {
    absl::StatusOr<std::string> text =
        bedrock::ReadFileToString(TestFilePath(name));
    EXPECT_THAT(text, IsOk());
    return text.value_or("");
  }
  void Write(std::string_view name, std::string_view text) {
    ASSERT_THAT(
        bedrock::WriteStringToFile(absl::StrCat(root_, "/", name), text),
        IsOk());
  }
  absl::StatusOr<IngestedTree> Ingest(bool dry_run = false) {
    return IngestTree(*store_, root_ + "/tree",
                      {.store_path = root_ + "/store",
                       .archives = {root_ + "/archives"},
                       .dry_run = dry_run});
  }
  // Whether the store has the bytes of `text` themselves; nullopt if it can not
  // make them at all.
  std::optional<bool> IsStored(std::string_view text) {
    absl::StatusOr<ObjectId> id = IdOf(*InMemory(text));
    EXPECT_THAT(id, IsOk());
    absl::StatusOr<std::shared_ptr<const Bytes>> bytes = store_->Get(*id);
    if (!bytes.ok()) return std::nullopt;
    absl::StatusOr<std::string> made = ReadAll(**bytes);
    EXPECT_THAT(made, IsOk());
    EXPECT_TRUE(*made == text);
    return store_->IsStored(*id).value_or(false);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(IngestTest, MakesFilesFromTheArchivesThatHaveThem) {
  Write("archives/a/solid.7z", Text("lzma.7z"));
  Write("archives/unused.7z", Text("arm.7z"));
  Write("archives/readme", "not an archive");
  Write("tree/a/renamed", Text("noise.bin"));
  Write("tree/text", Text("text.txt"));
  Write("tree/edited", "edited after it was unpacked");
  Write("tree/empty", "");
  for (bool dry_run : {true, false}) {
    ASSERT_OK_AND_ASSIGN(IngestedTree tree, Ingest(dry_run));
    EXPECT_EQ(tree.bytes, 700'028);
    EXPECT_EQ(tree.from_archives, 700'000);
    EXPECT_THAT(
        tree.archives,
        ElementsAre(
            AllOf(Field(&SearchedArchive::path, root_ + "/archives/a/solid.7z"),
                  Field(&SearchedArchive::files, 2),
                  Field(&SearchedArchive::is_stored, true),
                  Field(&SearchedArchive::problems, IsEmpty())),
            AllOf(Field(&SearchedArchive::path, root_ + "/archives/unused.7z"),
                  Field(&SearchedArchive::files, 0),
                  Field(&SearchedArchive::is_stored, false))));
    EXPECT_THAT(
        tree.loose,
        ElementsAre(AllOf(Field(&LooseFile::path, "./edited"),
                          Field(&LooseFile::size, 28),
                          Field(&LooseFile::reason, "no archive has it"))));
    if (dry_run) EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  }
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
  EXPECT_EQ(IsStored(Text("text.txt")), false);
  EXPECT_EQ(IsStored(Text("lzma.7z")), true);
  EXPECT_EQ(IsStored("edited after it was unpacked"), true);
  EXPECT_EQ(IsStored(Text("arm.7z")), std::nullopt);
}

TEST_F(IngestTest, TheTreeMayHaveTheArchiveItself) {
  Write("archives/copy.7z", Text("copy.7z"));
  Write("tree/copy.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  ASSERT_OK_AND_ASSIGN(IngestedTree tree, Ingest());
  EXPECT_THAT(tree.loose, IsEmpty());
  EXPECT_EQ(IsStored(Text("copy.7z")), true);
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

TEST_F(IngestTest, GivesTheSameManifestWithArchivesAndWithout) {
  Write("archives/copy.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  ASSERT_OK_AND_ASSIGN(IngestedTree with, Ingest());
  ASSERT_OK_AND_ASSIGN(IngestedTree again, Ingest());
  ASSERT_OK_AND_ASSIGN(
      IngestedTree without,
      IngestTree(*store_, root_ + "/tree", {.store_path = root_ + "/store"}));
  EXPECT_EQ(with.manifest, again.manifest);
  EXPECT_EQ(with.manifest, without.manifest);
  EXPECT_THAT(without.archives, IsEmpty());
  EXPECT_THAT(without.loose, IsEmpty());
}

TEST_F(IngestTest, AMissingDirectoryOfArchivesIsAnError) {
  EXPECT_THAT(IngestTree(*store_, root_ + "/tree",
                         {.store_path = root_ + "/store",
                          .archives = {root_ + "/nothing"}}),
              absl_testing::StatusIs(absl::StatusCode::kNotFound));
}

// What the headers of the archives list by size and CRC-32 is just what is
// found by the hashes of what was unpacked.
TEST_F(IngestTest, AgreesWithSizesAndChecksums) {
  using Sum = std::pair<uint64_t, uint32_t>;
  auto sum_of = [](std::string_view text) {
    Crc32 crc32;
    crc32.Update(bedrock::BlobOf(text));
    return Sum(text.size(), crc32.value());
  };
  std::set<Sum> listed;
  for (std::string_view name :
       {"bcj2", "delta", "deflate", "lzma2", "mixed", "ppmd", "separate"}) {
    std::string archive = Text(absl::StrCat(name, ".7z"));
    Write(absl::StrCat("archives/", name), archive);
    ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*InMemory(archive)));
    for (const absl::StatusOr<Block> &block : read.blocks) {
      ASSERT_THAT(block, IsOk());
      for (const Member &member : block->members) {
        ASSERT_TRUE(member.crc32.has_value());
        listed.insert(Sum(member.size, *member.crc32));
      }
    }
  }
  std::set<std::string> loose;
  for (std::string_view name : {"code.bin", "long_noise.bin", "mixed.bin",
                                "noise.bin", "text.txt", "noise_edited"}) {
    std::string text = Text(name == "noise_edited" ? "noise.bin" : name);
    if (name == "noise_edited") text.back() ^= 1;
    Write(absl::StrCat("tree/", name), text);
    if (!listed.contains(sum_of(text))) loose.insert(absl::StrCat("./", name));
  }
  EXPECT_THAT(loose, ElementsAre("./long_noise.bin", "./noise_edited"));
  ASSERT_OK_AND_ASSIGN(IngestedTree tree, Ingest());
  std::set<std::string> found;
  for (const LooseFile &file : tree.loose) found.insert(file.path);
  EXPECT_EQ(found, loose);
}

}  // namespace
}  // namespace refold
