// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/ingest.h"

#include <sys/stat.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/sdk.h"
#include "refold/store.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::SizeIs;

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

  absl::StatusOr<std::unique_ptr<Store>> Fresh() {
    store_ = nullptr;
    bedrock::RemoveAll(root_ + "/store");
    return Store::Open(root_ + "/store", AllFunctions(root_));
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
                  Field(&SearchedArchive::is_needed, true),
                  Field(&SearchedArchive::is_stored, false),
                  Field(&SearchedArchive::problems, IsEmpty())),
            AllOf(Field(&SearchedArchive::path, root_ + "/archives/unused.7z"),
                  Field(&SearchedArchive::files, 0),
                  Field(&SearchedArchive::is_needed, false))));
    EXPECT_THAT(
        tree.loose,
        ElementsAre(AllOf(Field(&LooseFile::path, "./edited"),
                          Field(&LooseFile::size, 28),
                          Field(&LooseFile::reason, "no archive has it"))));
    if (dry_run) EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  }
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
  EXPECT_EQ(IsStored(Text("text.txt")), false);
  // It is where it was.
  EXPECT_EQ(IsStored(Text("lzma.7z")), false);
  EXPECT_EQ(IsStored("edited after it was unpacked"), true);
  EXPECT_EQ(IsStored(Text("arm.7z")), std::nullopt);
}

TEST_F(IngestTest, StoresTheCheckpointsOfLongBlocks) {
  Write("archives/solid.7z", Text("lzma.7z"));
  Write("tree/text", Text("text.txt"));
  IngestOptions options = {.store_path = root_ + "/store",
                           .archives = {root_ + "/archives"},
                           .dry_run = true,
                           .checkpoint_spacing = {.bytes = 100'000}};
  ASSERT_OK_AND_ASSIGN(IngestedTree tried,
                       IngestTree(*store_, root_ + "/tree", options));
  EXPECT_GT(tried.checkpoint_bytes, 0);
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  options.dry_run = false;
  ASSERT_OK_AND_ASSIGN(IngestedTree tree,
                       IngestTree(*store_, root_ + "/tree", options));
  EXPECT_EQ(tree.checkpoint_bytes, tried.checkpoint_bytes);
  EXPECT_EQ(IsStored(Text("text.txt")), false);
  // The archive is short enough without any.
  options.checkpoint_spacing.bytes = 1'000'000;
  ASSERT_OK_AND_ASSIGN(tree, IngestTree(*store_, root_ + "/tree", options));
  EXPECT_EQ(tree.checkpoint_bytes, 0);

  for (double seconds : {0.0, -1.0, std::nan("")}) {
    options.checkpoint_spacing.seconds = seconds;
    EXPECT_THAT(IngestTree(*store_, root_ + "/tree", options),
                absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
  }
  options.checkpoint_spacing = {.bytes = 0};
  EXPECT_THAT(IngestTree(*store_, root_ + "/tree", options),
              absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(IngestTest, NeedsEachVolumeThatHasSomeOfAFile) {
  std::string content(2500, 'x');
  std::vector<RarredFile> members = {
      {.name = "a", .contents = content},
      {.name = "b", .contents = std::string(900, 'b')}};
  std::vector<std::string> volumes = RarVolumes(members, 4, 1000);
  ASSERT_THAT(volumes, SizeIs(4));
  for (size_t i = 0; i < volumes.size(); ++i) {
    // As old versions call them.
    Write(i == 0 ? "archives/a.rar" : absl::StrCat("archives/a.r0", i - 1),
          volumes[i]);
  }
  Write("tree/a/video", content);
  ASSERT_OK_AND_ASSIGN(IngestedTree tree, Ingest());
  EXPECT_THAT(tree.loose, IsEmpty());
  auto needed = [](std::string_view name, bool is_needed) {
    return AllOf(Field(&SearchedArchive::path, EndsWith(name)),
                 Field(&SearchedArchive::is_needed, is_needed));
  };
  EXPECT_THAT(tree.archives,
              ElementsAre(needed("a.r00", true), needed("a.r01", true),
                          needed("a.r02", false), needed("a.rar", true)));
  EXPECT_EQ(IsStored(content), false);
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

TEST_F(IngestTest, NothingIsLostWithTheTree) {
  Write("tree/a/copy.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  // By another way to it, too.
  ASSERT_THAT(bedrock::syscalls::symlinkat(
                  root_ + "/tree/a", bedrock::DirFd::kCwd, root_ + "/link"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(IngestedTree tree,
                       IngestTree(*store_, root_ + "/tree",
                                  {.store_path = root_ + "/store",
                                   .archives = {root_ + "/link"}}));
  EXPECT_THAT(tree.archives,
              ElementsAre(AllOf(Field(&SearchedArchive::is_needed, true),
                                Field(&SearchedArchive::is_stored, true))));
  bedrock::RemoveAll(root_ + "/tree");
  EXPECT_EQ(IsStored(Text("copy.7z")), true);
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

TEST_F(IngestTest, WhatIsInTheStoreIsNotTiedToALocatedArchive) {
  Write("tree/copy.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  ASSERT_THAT(IngestTree(*store_, root_ + "/tree",
                         {.store_path = root_ + "/store",
                          .archives = {root_ + "/tree"}}),
              IsOk());
  Write("archives/other.7z", Text("lzma.7z"));
  ASSERT_OK_AND_ASSIGN(IngestedTree again, Ingest());
  EXPECT_THAT(again.archives,
              ElementsAre(Field(&SearchedArchive::is_needed, false)));
  bedrock::RemoveAll(root_ + "/archives");
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

TEST_F(IngestTest, RepairsWhatIsDamagedInTheStore) {
  // One byte of the stored object is another.
  auto damage = [&](std::string_view name) {
    ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(Text(name))));
    std::string hex = id.Hex();
    std::string file = absl::StrCat(root_, "/store/objects/", hex.substr(0, 2),
                                    "/", hex.substr(2));
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(file));
    ASSERT_FALSE(bytes.empty());
    bytes.back() = static_cast<char>(bytes.back() ^ 1);
    ASSERT_THAT(bedrock::WriteStringToFile(file, bytes), IsOk());
  };
  Write("tree/noise", Text("noise.bin"));
  Write("archives/copy.7z", Text("copy.7z"));
  ASSERT_THAT(store_->Put(*InMemory(Text("noise.bin"))), IsOk());
  damage("noise.bin");
  ASSERT_THAT(Ingest(), IsOk());
  EXPECT_EQ(IsStored(Text("noise.bin")), true);

  // What a file is made from.
  Write("tree/text", Text("text.txt"));
  Write("tree/lzma.7z", Text("lzma.7z"));
  Write("archives/lzma.7z", Text("lzma.7z"));
  ASSERT_THAT(Ingest(), IsOk());
  damage("lzma.7z");
  ASSERT_THAT(Ingest(), IsOk());
  bedrock::RemoveAll(root_ + "/tree");
  bedrock::RemoveAll(root_ + "/archives");
  EXPECT_EQ(IsStored(Text("text.txt")), false);
}

TEST_F(IngestTest, RepairsAFileWhoseRecipeIsDamaged) {
  Write("tree/noise", Text("noise.bin"));
  Write("archives/copy.7z", Text("copy.7z"));
  ASSERT_THAT(Ingest(), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(Text("noise.bin"))));
  std::string hex = id.Hex();
  Write(absl::StrCat("store/recipes/", hex.substr(0, 2), "/", hex.substr(2)),
        "damaged");
  ASSERT_THAT(store_->FindRecipe(id), StatusIs(absl::StatusCode::kDataLoss));
  for (bool dry_run : {true, false}) ASSERT_THAT(Ingest(dry_run), IsOk());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(Text("noise.bin")));
}

// The recipe of the block that the file is a slice of.
TEST_F(IngestTest, StoresAFileWhoseBlockHasADamagedRecipe) {
  Write("tree/noise", Text("noise.bin"));
  Write("archives/lzma.7z", Text("lzma.7z"));
  ASSERT_THAT(Ingest(), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(Text("noise.bin"))));
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe, store_->FindRecipe(id));
  ASSERT_TRUE(recipe.has_value());
  ASSERT_THAT(recipe->inputs, SizeIs(1));
  std::string hex = recipe->inputs[0].Hex();
  Write(absl::StrCat("store/recipes/", hex.substr(0, 2), "/", hex.substr(2)),
        "damaged");
  // One that the store has, and a new one from the same block.
  Write("tree/text", Text("text.txt"));
  for (bool dry_run : {true, false}) ASSERT_THAT(Ingest(dry_run), IsOk());
  for (std::string_view name : {"noise.bin", "text.txt"}) {
    ASSERT_OK_AND_ASSIGN(id, IdOf(*InMemory(Text(name))));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
    EXPECT_THAT(ReadAll(*read), IsOkAndHolds(Text(name)));
  }
}

// The store makes the file from another archive, but the one that is given now
// has it in a block whose recipe is damaged. In the deep archive as well.
TEST_F(IngestTest, StoresAFileThatIsInABlockWithADamagedRecipe) {
  for (std::string_view name : {"noise", "text"}) {
    ASSERT_THAT(bedrock::MakeDirectory(absl::StrCat(root_, "/", name)), IsOk());
  }
  for (Mode mode : {Mode::kNormal, Mode::kDeep}) {
    std::string store_path = absl::StrCat(root_, "/store", mode == Mode::kDeep);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(store_path, AllFunctions(root_)));
    auto ingest = [&](std::string_view tree, std::string_view archive,
                      bool dry_run = false) {
      return IngestTree(*store, absl::StrCat(root_, "/", tree),
                        {.store_path = store_path,
                         .archives = {absl::StrCat(root_, "/", archive)},
                         .dry_run = dry_run,
                         .mode = mode});
    };
    Write("noise/noise", Text("noise.bin"));
    Write("text/text", Text("text.txt"));
    Write("copy.7z", Text("copy.7z"));
    Write("lzma.7z", Text("lzma.7z"));
    ASSERT_THAT(ingest("noise", "copy.7z"), IsOk());
    ASSERT_THAT(ingest("text", "lzma.7z"), IsOk());
    ASSERT_OK_AND_ASSIGN(ObjectId text, IdOf(*InMemory(Text("text.txt"))));
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe, store->FindRecipe(text));
    ASSERT_TRUE(recipe.has_value());
    ASSERT_THAT(recipe->inputs, SizeIs(1));
    std::string hex = recipe->inputs[0].Hex();
    ASSERT_THAT(bedrock::WriteStringToFile(
                    absl::StrCat(store_path, "/recipes/", hex.substr(0, 2), "/",
                                 hex.substr(2)),
                    "damaged"),
                IsOk());
    for (std::string_view tree : {"noise", "text"}) {
      for (bool dry_run : {true, false}) {
        EXPECT_THAT(ingest(tree, "lzma.7z", dry_run), IsOk());
      }
    }
    for (std::string_view name : {"noise.bin", "text.txt"}) {
      ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(Text(name))));
      ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store->Get(id));
      EXPECT_THAT(ReadAll(*read), IsOkAndHolds(Text(name)));
    }
  }
}

TEST_F(IngestTest, LocatesAnotherArchiveForADamagedOne) {
  Write("first.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  ASSERT_THAT(store_->Locate(root_ + "/first.7z"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      struct stat stat,
      bedrock::syscalls::fstatat(bedrock::DirFd::kCwd, root_ + "/first.7z"));
  std::string bytes = Text("copy.7z");
  bytes.back() = static_cast<char>(bytes.back() ^ 1);
  Write("first.7z", bytes);
  const std::array kTimes = {stat.st_mtim, stat.st_mtim};
  ASSERT_THAT(bedrock::syscalls::utimensat(
                  bedrock::DirFd::kCwd, root_ + "/first.7z", kTimes.data(), 0),
              IsOk());
  Write("archives/second.7z", Text("copy.7z"));
  ASSERT_OK_AND_ASSIGN(IngestedTree tree, Ingest());
  EXPECT_THAT(tree.archives,
              ElementsAre(Field(&SearchedArchive::located,
                                EndsWith("/archives/second.7z"))));
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

TEST_F(IngestTest, KeepsTheArchiveThatItLocatedFirst) {
  Write("archives/a/first.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  ASSERT_THAT(Ingest(), IsOk());
  Write("second.7z", Text("copy.7z"));
  ASSERT_OK_AND_ASSIGN(IngestedTree tree,
                       IngestTree(*store_, root_ + "/tree",
                                  {.store_path = root_ + "/store",
                                   .archives = {root_ + "/second.7z"}}));
  // It says which of them has to stay.
  EXPECT_THAT(tree.archives,
              ElementsAre(AllOf(Field(&SearchedArchive::is_needed, true),
                                Field(&SearchedArchive::located,
                                      EndsWith("/archives/a/first.7z")))));
  ASSERT_THAT(bedrock::syscalls::unlink(root_ + "/second.7z"), IsOk());
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

// Whether the first is gone before the second is found, or after it.
TEST_F(IngestTest, NeedsOnlyTheArchiveThatItNamed) {
  for (bool is_gone : {true, false}) {
    std::string first = absl::StrCat("archives/a/first", is_gone, ".7z");
    std::string noise = Text("noise.bin");
    Write(first, Text("copy.7z"));
    Write("tree/noise", noise);
    ASSERT_THAT(Ingest(), IsOk());
    std::string second = absl::StrCat(root_, "/second", is_gone, ".7z");
    ASSERT_THAT(bedrock::WriteStringToFile(second, Text("lzma.7z")), IsOk());
    first = absl::StrCat(root_, "/", first);
    if (is_gone) ASSERT_THAT(bedrock::syscalls::unlink(first), IsOk());
    ASSERT_OK_AND_ASSIGN(
        IngestedTree tree,
        IngestTree(*store_, root_ + "/tree",
                   {.store_path = root_ + "/store", .archives = {second}}));
    EXPECT_THAT(tree.archives,
                ElementsAre(Field(&SearchedArchive::is_needed, true)));
    if (!is_gone) ASSERT_THAT(bedrock::syscalls::unlink(first), IsOk());
    EXPECT_EQ(IsStored(noise), false);
    ASSERT_THAT(bedrock::syscalls::unlink(second), IsOk());
    ASSERT_OK_AND_ASSIGN(store_, Fresh());
  }
}

TEST_F(IngestTest, CopiesAnArchiveThatTheTreeHasToo) {
  // As through a mount, it is not seen that both are one.
  Write("tree/copy.7z", Text("copy.7z"));
  Write("tree/noise", Text("noise.bin"));
  Write("archives/copy.7z", Text("copy.7z"));
  ASSERT_THAT(Ingest(), IsOk());
  bedrock::RemoveAll(root_ + "/tree");
  bedrock::RemoveAll(root_ + "/archives");
  EXPECT_EQ(IsStored(Text("copy.7z")), true);
  EXPECT_EQ(IsStored(Text("noise.bin")), false);
}

TEST_F(IngestTest, DoesNotLocateTheFilesOfTheStore) {
  ASSERT_THAT(store_->Put(*InMemory(Text("copy.7z"))), IsOk());
  ASSERT_OK_AND_ASSIGN(
      IngestedTree tree,
      IngestTree(*store_, root_ + "/tree",
                 {.store_path = root_ + "/store", .archives = {root_}}));
  EXPECT_THAT(tree.archives, IsEmpty());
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
