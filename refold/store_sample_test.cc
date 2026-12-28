// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every released form of the store is read by this refold.
//
// If this fails, the change must not be released: a store that somebody has
// cannot be read any more. A sample in testonly/stores is never changed, made
// again or removed.
//
// Before a form of the store is released, it gets the next one:
//
//   mkdir -p refold/testonly/stores
//   bazel run //refold:make_store_sample > refold/testonly/stores/N.txt
//
// and a line in kSamples.
//
// The stored files are in it in hexadecimal, so russ has to approve it
// (docs/rules/data/no-binary-files.md). What the functions make, and that they
// read what was packed before, is pinned by function_outputs_test.
#include "refold/store_sample.h"

#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/note.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/functions.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

// The files in testonly/stores. None is ever taken out.
constexpr std::initializer_list<std::string_view> kSamples = {};

std::string KindOf(std::string_view line) {
  return std::string(line.substr(0, line.find(' ')));
}

class StoreSampleTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "sample"));
  }

  absl::StatusOr<std::string> Unpack(const StoreSample &sample) {
    ASSIGN_OR_RETURN(std::string made,
                     bedrock::MakeTempDirectory(root_, "one"));
    std::string directory = absl::StrCat(made, "/store");
    RETURN_IF_ERROR(UnpackStoreSample(sample, directory));
    return directory;
  }

  // What this refold finds in the sample, of the kinds that it says it has. A
  // later one may know more kinds.
  absl::StatusOr<std::vector<std::string>> Found(const StoreSample &sample) {
    ASSIGN_OR_RETURN(std::string directory, Unpack(sample));
    ASSIGN_OR_RETURN(std::vector<std::string> found,
                     DescribeStore(directory, root_));
    std::set<std::string> kinds;
    for (const std::string &line : sample.has) kinds.insert(KindOf(line));
    std::erase_if(found, [&](const std::string &line) {
      return !kinds.contains(KindOf(line));
    });
    return found;
  }

  // Reads the sample, and does with it what changes a store.
  void TryAll(const StoreSample &sample) {
    ASSERT_FALSE(sample.has.empty());
    EXPECT_THAT(Found(sample),
                IsOkAndHolds(UnorderedElementsAreArray(sample.has)));
    ASSERT_NO_FATAL_FAILURE(Undo(sample));
    ASSERT_NO_FATAL_FAILURE(Free(sample));
  }

  // Of `before`, which the store had, all that was asked for, but for what only
  // is a file outside.
  static void ExpectNeededIsRead(Store &store,
                                 const std::vector<ObjectId> &before) {
    ASSERT_OK_AND_ASSIGN(absl::flat_hash_set<ObjectId> needed, store.Needed());
    for (const ObjectId &id : before) {
      if (!needed.contains(id)) continue;
      ASSERT_OK_AND_ASSIGN(std::optional<Place> place, store.FindPlace(id));
      if (place.has_value()) continue;
      EXPECT_THAT(store.Verify(id), IsOk()) << id.Hex();
    }
  }

  void Undo(const StoreSample &sample) {
    ASSERT_OK_AND_ASSIGN(std::string directory, Unpack(sample));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(directory, AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(std::vector<ObjectId> all, store->List());
    size_t undone = 0;
    for (const ObjectId &id : all) {
      ASSERT_OK_AND_ASSIGN(std::optional<Former> former, store->FindFormer(id));
      if (!former.has_value()) continue;
      ASSERT_THAT(store->Undo(id), IsOk());
      ASSERT_OK_AND_ASSIGN(std::optional<Recipe> now, store->FindRecipe(id));
      EXPECT_THAT(now.has_value(), Eq(!former->has_bytes));
      ++undone;
    }
    EXPECT_THAT(undone, Gt(0U));
    ExpectNeededIsRead(*store, all);
  }

  void Free(const StoreSample &sample) {
    ASSERT_OK_AND_ASSIGN(std::string directory, Unpack(sample));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(directory, AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(std::vector<ObjectId> all, store->List());
    ASSERT_OK_AND_ASSIGN(absl::flat_hash_set<ObjectId> needed, store->Needed());
    ASSERT_THAT(store->Free([](const Store::Spare & /*spare*/,
                               const absl::Status &status) { return status; }),
                IsOk());
    EXPECT_THAT(store->FindSpare(), IsOkAndHolds(IsEmpty()));
    EXPECT_THAT(store->Needed(), IsOkAndHolds(Eq(needed)));
    ExpectNeededIsRead(*store, all);
  }

  std::string root_;
};

TEST_F(StoreSampleTest, EveryReleasedStoreIsRead) {
  const std::string kDirectory = "refold/testonly/stores";
  std::vector<std::string> found;
  std::error_code error;
  for (const auto &file :
       std::filesystem::directory_iterator(kDirectory, error)) {
    found.push_back(file.path().filename().string());
  }
  // There is no such directory before the first release.
  ASSERT_TRUE(!error || (kSamples.size() == 0)) << error.message();
  EXPECT_THAT(found, UnorderedElementsAreArray(kSamples));
  for (std::string_view name : kSamples) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(
        std::string text,
        bedrock::ReadFileToString(absl::StrCat(kDirectory, "/", name)));
    ASSERT_OK_AND_ASSIGN(StoreSample sample, DecodeStoreSample(text));
    ASSERT_NO_FATAL_FAILURE(TryAll(sample));
  }
}

TEST_F(StoreSampleTest, TheNextSampleHasEverything) {
  ASSERT_OK_AND_ASSIGN(StoreSample sample, MakeStoreSample(root_));
  ASSERT_OK_AND_ASSIGN(StoreSample read,
                       DecodeStoreSample(EncodeStoreSample(sample)));
  EXPECT_TRUE(read == sample);
  ASSERT_NO_FATAL_FAILURE(TryAll(read));

  // Something of each kind that the store has a directory for, and of each that
  // the description knows.
  std::set<std::string> directories;
  for (const auto &[path, contents] : sample.files) {
    directories.insert(path.substr(0, path.find('/')));
  }
  EXPECT_THAT(directories, UnorderedElementsAre("refold-store", "objects",
                                                "recipes", "places", "hashes",
                                                "roots", "former", "tried"));
  std::set<std::string> kinds;
  for (const std::string &line : sample.has) {
    kinds.insert(KindOf(line));
  }
  EXPECT_THAT(
      kinds, UnorderedElementsAre("object", "recipe", "place", "root", "former",
                                  "former-recipe", "written", "file-system",
                                  "not-looked-for", "inode", "entry"));
}

// Or a refold that reads one of them in another way would pass.
TEST_F(StoreSampleTest, EveryFileOfASampleCounts) {
  ASSERT_OK_AND_ASSIGN(const StoreSample kSample, MakeStoreSample(root_));
  for (const auto &[path, contents] : kSample.files) {
    SCOPED_TRACE(path);
    // Hints (store_sample.cc).
    if (contents.empty() || path.starts_with("tried/")) continue;
    StoreSample damaged = kSample;
    char &byte = damaged.files[path][contents.size() / 2];
    byte = static_cast<char>(byte ^ 1);
    EXPECT_THAT(Found(damaged),
                Not(IsOkAndHolds(UnorderedElementsAreArray(kSample.has))));
  }
}

TEST_F(StoreSampleTest, OthersAreNoSamples) {
  for (std::string_view text :
       {"", "refold store sample 1", "refold store sample 2\n",
        "refold store sample 1\n00\n", "refold store sample 1\nfile a\n0\n"}) {
    EXPECT_FALSE(DecodeStoreSample(text).ok()) << text;
  }
  EXPECT_THAT(DecodeStoreSample("refold store sample 1\nfile a\n00ff\n"),
              IsOk());
}

}  // namespace
}  // namespace refold
