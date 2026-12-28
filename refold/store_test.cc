// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/store.h"

#include <sys/resource.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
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
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/join.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/pieces.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/hash.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::Pair;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// Counts the reads that begin at the first byte.
class Counted : public Bytes {
 public:
  Counted(std::unique_ptr<const Bytes> bytes, int &reads)
      : bytes_(std::move(bytes)), reads_(reads) {}
  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    if (offset == 0) ++reads_;
    return bytes_->ReadAt(offset, out);
  }

 private:
  std::unique_ptr<const Bytes> bytes_;
  int &reads_;
};

// Its inputs one after another, and then its parameters. `broken` makes it
// change the last byte, as a later version by mistake would.
class Append : public Function {
 public:
  Append(const bool &broken, int &reads, int &opened)
      : broken_(broken), reads_(reads), opened_(opened) {}
  std::string_view name() const override { return "append"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    ++opened_;
    std::string last(parameters);
    if (broken_ && !last.empty()) last.back() ^= 1;
    std::vector<std::unique_ptr<const Bytes>> parts;
    ASSIGN_OR_RETURN(parts.emplace_back(), Join(inputs));
    parts.push_back(InMemory(last));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> joined,
                     Join(std::move(parts)));
    if (parameters != "counted") return joined;
    return std::make_unique<Counted>(std::move(joined), reads_);
  }

 private:
  const bool &broken_;
  int &reads_;
  int &opened_;
};

// Says that it has read what it has not.
class Unread : public Bytes {
 public:
  uint64_t size() const override { return 3; }
  absl::Status ReadAt(uint64_t /*offset*/,
                      std::span<uint8_t> /*out*/) const override {
    return absl::OkStatus();
  }
};
class MakeUnread : public Function {
 public:
  std::string_view name() const override { return "unread"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view /*parameters*/, Inputs /*inputs*/) const override {
    return std::make_unique<Unread>();
  }
};

// The one input. It keeps its work, and counts how often it is opened.
class Keeping : public Function {
 public:
  explicit Keeping(int &opened) : opened_(opened) {}
  std::string_view name() const override { return "keeping"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view /*parameters*/, Inputs inputs) const override {
    ++opened_;
    return Join(inputs);
  }

 private:
  int &opened_;
};

// Its inputs one after another, and then its parameters. A read may take any
// time, it says.
class DeepAppend : public Function {
 public:
  std::string_view name() const override { return "deep-append"; }
  uint32_t version() const override { return 1; }
  bool is_deep() const override { return true; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    std::vector<std::unique_ptr<const Bytes>> parts;
    ASSIGN_OR_RETURN(parts.emplace_back(), Join(inputs));
    parts.push_back(InMemory(parameters));
    return Join(std::move(parts));
  }
};

// Outside of a macro: it is a macro that expands to its own name.
constexpr int kOpenFiles = RLIMIT_NOFILE;

ObjectId IdOf(std::string_view text) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(text));
  return {.hash = hash.Digest()};
}

// The recipe of `whole`: `inputs`, and then `end`.
Recipe Appended(std::string_view whole, std::vector<ObjectId> inputs,
                std::string_view end) {
  return {.object = IdOf(whole),
          .size = whole.size(),
          .function = "append",
          .version = 1,
          .parameters = std::string(end),
          .inputs = std::move(inputs)};
}

// Three parts and a bit, none of which is as another.
std::string LargeContent() {
  std::string content;
  while (content.size() <= 3 * kPartBytes) {
    absl::StrAppend(&content, content.size(), " ");
  }
  return content;
}

class StoreTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string root, bedrock::MakeTempDirectory(
                                               testing::TempDir(), "refold"));
    path_ = root + "/store";
    ASSERT_THAT(Reopen(), IsOk());
  }

  absl::Status Reopen() {
    store_ = nullptr;
    ASSIGN_OR_RETURN(store_, Store::Open(path_, OurFunctions(),
                                         Store::IfMissing::kMake, version_));
    return absl::OkStatus();
  }
  Functions OurFunctions() {
    return Functions(std::make_unique<Keeping>(opened_),
                     std::make_unique<Append>(broken_, reads_, appended_),
                     std::make_unique<MakeUnread>(),
                     std::make_unique<DeepAppend>());
  }

  std::string FileOf(std::string_view kind, std::string_view object) {
    std::string hex = IdOf(object).Hex();
    return absl::StrCat(path_, "/", kind, "/", hex.substr(0, 2), "/",
                        hex.substr(2));
  }
  // As a disk that goes bad would.
  void Damage(const std::string &file) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(file));
    bytes.back() ^= 1;
    ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
    ASSERT_THAT(bedrock::WriteStringToFile(file, bytes), IsOk());
  }

  // Past the checks of Commit.
  void WriteRecipe(std::string_view object, const Recipe &recipe) {
    std::string file = FileOf("recipes", object);
    ASSERT_THAT(bedrock::OkIfErrno(bedrock::syscalls::mkdir(
                                       file.substr(0, file.rfind('/')), 0777),
                                   EEXIST),
                IsOk());
    ASSERT_THAT(bedrock::WriteStringToFile(file, EncodeRecipe(recipe)), IsOk());
  }

  absl::StatusOr<std::string> Read(std::string_view object) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     store_->Get(IdOf(object)));
    return ReadAll(*bytes);
  }
  absl::Status CommitOne(Recipe recipe,
                         std::unique_ptr<const Bytes> original = nullptr) {
    std::vector<Conversion> plan = {
        {.recipe = std::move(recipe), .original = original.get()}};
    return store_->Commit(plan);
  }

  bool broken_ = false;
  int reads_ = 0;
  int opened_ = 0;
  int appended_ = 0;
  std::string version_ = "first";
  std::string path_;
  std::unique_ptr<Store> store_;
};

TEST_F(StoreTest, KeepsObjectsByTheHashOfTheirBytes) {
  // More than one block of a copy, and not whole pages.
  std::string large;
  for (int i = 0; large.size() < 2'100'001; ++i) absl::StrAppend(&large, i);
  for (std::string_view object : {std::string_view("abc"), std::string_view(""),
                                  std::string_view(large)}) {
    EXPECT_THAT(store_->Put(*InMemory(object)), IsOkAndHolds(IdOf(object)));
    EXPECT_THAT(store_->Put(*InMemory(object)), IsOkAndHolds(IdOf(object)));
    ASSERT_THAT(Reopen(), IsOk());
    EXPECT_THAT(Read(object), IsOkAndHolds(object));
    EXPECT_THAT(store_->IsStored(IdOf(object)), IsOkAndHolds(true));
    EXPECT_THAT(store_->Verify(IdOf(object)), IsOk());
  }
  EXPECT_THAT(bedrock::ReadFileToString(FileOf("objects", "abc")),
              IsOkAndHolds("abc"));
}

TEST_F(StoreTest, SaysWhatItDoesNotHave) {
  EXPECT_THAT(Read("abc"), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(std::nullopt));
}

TEST_F(StoreTest, ListsWhatItHasBytesOrARecipeOf) {
  EXPECT_THAT(store_->List(), IsOkAndHolds(ElementsAre()));
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("ab", {}, "ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  std::vector<ObjectId> both = {IdOf("ab"), IdOf("abc")};
  absl::c_sort(both);
  EXPECT_THAT(store_->List(), IsOkAndHolds(both));
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "ab") + "~", ""),
              IsOk());
  EXPECT_THAT(store_->List(), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, MakesNothingWhereItIsToFindAStore) {
  std::string other = path_ + "/objects";
  for (const std::string &path : {other, path_ + "/none"}) {
    EXPECT_THAT(Store::Open(path, OurFunctions(), Store::IfMissing::kFail),
                StatusIs(absl::StatusCode::kNotFound));
  }
  EXPECT_THAT(bedrock::ListDirectory(other), IsOkAndHolds(ElementsAre()));
  store_ = nullptr;
  EXPECT_THAT(Store::Open(path_, OurFunctions(), Store::IfMissing::kFail),
              IsOk());
}

TEST_F(StoreTest, AWholeReadEndsWithTheCheckOfTheId) {
  std::string read;
  auto append = [&](uint64_t offset, std::span<const uint8_t> data) {
    EXPECT_EQ(offset, read.size());
    read.append(data.begin(), data.end());
    return absl::OkStatus();
  };
  EXPECT_THAT(ReadWhole(MemoryBytes("abc"), IdOf("abc"), append), IsOk());
  EXPECT_EQ(read, "abc");
  read.clear();
  EXPECT_THAT(ReadWhole(MemoryBytes("abc"), IdOf("abd"), append),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, APlanChecksWhatItsObjectsShareOnce) {
  ASSERT_THAT(CommitOne(Appended("counted", {}, "counted")), IsOk());
  auto reads_of = [&](std::string_view a, std::string_view b) {
    reads_ = 0;
    std::vector<Conversion> plan;
    for (std::string_view end : {a, b}) {
      plan.push_back({.recipe = Appended(absl::StrCat("counted", end),
                                         {IdOf("counted")}, end),
                      .original = nullptr});
      if (a == b) break;
    }
    EXPECT_THAT(store_->Commit(plan), IsOk());
    return reads_;
  };
  int for_one = reads_of("a", "a");
  int for_two = reads_of("b", "c");
  EXPECT_EQ(for_two, 2 * for_one - 1);
}

TEST_F(StoreTest, APlanMayHaveMoreFilesThanCanBeOpen) {
  ASSERT_OK_AND_ASSIGN(struct rlimit limit,
                       bedrock::syscalls::getrlimit(kOpenFiles));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, limit), IsOk());
  };
  struct rlimit low = limit;
  low.rlim_cur = 64;
  ASSERT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, low), IsOk());
  std::vector<Conversion> plan;
  for (int i = 0; i < 100; ++i) {
    std::string part = absl::StrCat("part ", i);
    ASSERT_THAT(store_->Put(*InMemory(part)), IsOk());
    plan.push_back({.recipe = Appended(part + "!", {IdOf(part)}, "!"),
                    .original = nullptr});
  }
  EXPECT_THAT(store_->Commit(plan), IsOk());
}

TEST_F(StoreTest, AnObjectMayBeMadeOfMoreFilesThanCanBeOpen) {
  std::string whole;
  std::vector<ObjectId> parts;
  for (int i = 0; i < 300; ++i) {
    std::string part = absl::StrCat("part ", i, ";");
    ASSERT_THAT(store_->Put(*InMemory(part)), IsOk());
    parts.push_back(IdOf(part));
    whole += part;
  }
  ASSERT_OK_AND_ASSIGN(struct rlimit limit,
                       bedrock::syscalls::getrlimit(kOpenFiles));
  absl::Cleanup restore = [&] {
    EXPECT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, limit), IsOk());
  };
  struct rlimit low = limit;
  low.rlim_cur = 200;
  ASSERT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, low), IsOk());
  ASSERT_THAT(store_->Put(*InMemory(whole)), IsOk());
  ASSERT_THAT(CommitOne(Appended(whole, parts, "")), IsOk());
  ASSERT_THAT(store_->RemoveStored(IdOf(whole)), IsOk());
  EXPECT_THAT(Read(whole), IsOkAndHolds(whole));
  EXPECT_THAT(store_->Verify(IdOf(whole)), IsOk());
}

TEST_F(StoreTest, SharesWhatAFunctionKeepsItsWorkIn) {
  ASSERT_OK_AND_ASSIGN(ObjectId packed, store_->Put(*InMemory("ab")));
  Recipe block = {.object = IdOf("abab"),
                  .size = 4,
                  .function = "keeping",
                  .version = 1,
                  .parameters = "",
                  .inputs = {packed, packed}};
  std::vector<Conversion> plan = {{.recipe = block, .original = nullptr}};
  for (std::string_view end : {"1", "2", "3"}) {
    plan.push_back(
        {.recipe = Appended(absl::StrCat("abab", end), {block.object}, end),
         .original = nullptr});
  }
  ASSERT_THAT(store_->Commit(plan), IsOk());
  EXPECT_EQ(opened_, 1);
  for (std::string_view whole : {"abab1", "abab2", "abab3"}) {
    EXPECT_THAT(Read(whole), IsOkAndHolds(whole));
  }
  EXPECT_EQ(opened_, 2);

  // Not what was made before, but what the disk has now.
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "ab"), "xy"),
              IsOk());
  EXPECT_THAT(store_->Verify(IdOf("abab1")),
              StatusIs(absl::StatusCode::kDataLoss));
  ASSERT_THAT(Reopen(), IsOk());
  // What a read left that failed is not used again.
  EXPECT_THAT(Read("abab1"), StatusIs(absl::StatusCode::kDataLoss));
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  EXPECT_THAT(Read("abab1"), IsOkAndHolds("abab1"));
}

// However many of the others it is made from.
TEST_F(StoreTest, KeepsWorkThatStandsOnOtherWork) {
  std::vector<Conversion> plan;
  std::string whole;
  auto add = [&](const std::string &content, std::vector<ObjectId> inputs) {
    Recipe recipe = Appended(content, std::move(inputs), "");
    recipe.function = "keeping";
    plan.push_back({.recipe = recipe, .original = nullptr});
  };
  std::vector<ObjectId> inputs;
  for (std::string_view one : {"a", "b", "c", "d", "e", "f"}) {
    ASSERT_OK_AND_ASSIGN(ObjectId stored, store_->Put(*InMemory(one)));
    std::string twice = absl::StrCat(one, one);
    add(twice, {stored, stored});
    inputs.push_back(IdOf(twice));
    whole += twice;
  }
  add(whole, inputs);
  ASSERT_THAT(store_->Commit(plan), IsOk());
  opened_ = 0;
  for (int i = 0; i < 3; ++i) {
    EXPECT_THAT(Read(whole), IsOkAndHolds(whole));
  }
  EXPECT_EQ(opened_, 7);
}

TEST_F(StoreTest, VerifiesWhatManyShareOnce) {
  ASSERT_OK_AND_ASSIGN(ObjectId packed, store_->Put(*InMemory("ab")));
  Recipe block = {.object = IdOf("abab"),
                  .size = 4,
                  .function = "keeping",
                  .version = 1,
                  .parameters = "",
                  .inputs = {packed, packed}};
  std::vector<Conversion> plan = {{.recipe = block, .original = nullptr}};
  for (int i = 0; i < 20; ++i) {
    std::string end = absl::StrCat(i);
    plan.push_back(
        {.recipe = Appended(absl::StrCat("abab", end), {block.object}, end),
         .original = nullptr});
  }
  ASSERT_THAT(store_->Commit(plan), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId other, store_->Put(*InMemory("other")));
  ASSERT_OK_AND_ASSIGN(std::vector<ObjectId> all, store_->List());

  opened_ = 0;
  std::vector<ObjectId> good;
  std::vector<ObjectId> bad;
  auto report = [&](const ObjectId &id, const absl::Status &status) {
    (status.ok() ? good : bad).push_back(id);
    return absl::OkStatus();
  };
  ASSERT_THAT(store_->VerifyEach(all, report), IsOk());
  EXPECT_THAT(good, testing::UnorderedElementsAreArray(all));
  EXPECT_THAT(bad, testing::IsEmpty());
  EXPECT_EQ(opened_, 1);

  // The damage is found once, and is that of all above it.
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "ab"), "xy"),
              IsOk());
  opened_ = 0;
  good.clear();
  ASSERT_THAT(store_->VerifyEach(all, report), IsOk());
  EXPECT_THAT(good, ElementsAre(other));
  EXPECT_THAT(bad, testing::SizeIs(all.size() - 1));
  EXPECT_EQ(opened_, 0);
  // Some alone, without what they are made from.
  bad.clear();
  std::vector<ObjectId> some = {IdOf("abab3"), IdOf("abab3"), IdOf("none")};
  ASSERT_THAT(store_->VerifyEach(some, report), IsOk());
  EXPECT_THAT(bad, ElementsAre(IdOf("abab3"), IdOf("none")));
  EXPECT_THAT(store_->VerifyEach(all,
                                 [](const ObjectId &, const absl::Status &) {
                                   return absl::AbortedError("stop");
                                 }),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(StoreTest, ForgetsWhatWasMadeOfRemovedBytes) {
  ASSERT_OK_AND_ASSIGN(ObjectId a, store_->Put(*InMemory("a")));
  ASSERT_OK_AND_ASSIGN(ObjectId ab, store_->Put(*InMemory("ab")));
  Recipe kept = {.object = IdOf("abab"),
                 .size = 4,
                 .function = "keeping",
                 .version = 1,
                 .parameters = "",
                 .inputs = {ab, ab}};
  std::vector<Conversion> plan = {
      {.recipe = Appended("ab", {a}, "b"), .original = nullptr},
      {.recipe = kept, .original = nullptr}};
  ASSERT_THAT(store_->Commit(plan), IsOk());
  EXPECT_THAT(Read("abab"), IsOkAndHolds("abab"));
  ASSERT_THAT(store_->RemoveStored(ab), IsOk());
  EXPECT_THAT(Read("abab"), IsOkAndHolds("abab"));
  EXPECT_EQ(opened_, 3);
}

TEST_F(StoreTest, LocatesAFileWithoutCopyingIt) {
  std::string file = path_ + ".file";
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abc"), IsOk());
  EXPECT_THAT(store_->Locate(file), IsOkAndHolds(IdOf("abc")));
  ASSERT_THAT(CommitOne(Appended("abcd", {IdOf("abc")}, "d")), IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  EXPECT_THAT(store_->List(),
              IsOkAndHolds(UnorderedElementsAre(IdOf("abc"), IdOf("abcd"))));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
  EXPECT_THAT(store_->Verify(IdOf("abcd")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::optional<Place> place,
                       store_->FindPlace(IdOf("abc")));
  ASSERT_TRUE(place.has_value());
  EXPECT_THAT(place->path, HasSubstr("store.file"));

  // Another file in its place is not it, whatever is in it.
  auto set_time = [&](time_t seconds) {
    const std::array kTimes = {timespec{.tv_sec = seconds, .tv_nsec = 0},
                               timespec{.tv_sec = seconds, .tv_nsec = 0}};
    ASSERT_THAT(bedrock::syscalls::utimensat(bedrock::DirFd::kCwd, file,
                                             kTimes.data(), 0),
                IsOk());
  };
  set_time(1);
  EXPECT_THAT(Read("abcd"),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("has changed")));
  EXPECT_THAT(store_->Locate(file), IsOkAndHolds(IdOf("abc")));
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));

  // Verify finds one that was changed in secret.
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abx"), IsOk());
  set_time(1);
  EXPECT_THAT(store_->Verify(IdOf("abcd")),
              StatusIs(absl::StatusCode::kDataLoss));

  ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
  EXPECT_THAT(Read("abcd"), StatusIs(absl::StatusCode::kNotFound,
                                     HasSubstr("is not there any more")));
  // The bytes, or a recipe, take its place.
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
}

TEST_F(StoreTest, ARecipeDoesWithoutAFileThatCannotBeReached) {
  std::string link = path_ + ".link";
  ASSERT_THAT(bedrock::WriteStringToFile(link, "abc"), IsOk());
  ASSERT_THAT(store_->Locate(link), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(link), IsOk());
  // ELOOP, whoever runs the test.
  ASSERT_THAT(bedrock::syscalls::symlinkat(link, bedrock::DirFd::kCwd, link),
              IsOk());
  EXPECT_FALSE(Read("abc").ok());
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, VerifiesALocatedFileThatHasADamagedRecipeToo) {
  std::string file = path_ + ".file";
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abc"), IsOk());
  ASSERT_THAT(store_->Locate(file), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "ab"), "xy"),
              IsOk());
  std::vector<ObjectId> bad;
  ASSERT_THAT(store_->VerifyEach(
                  std::vector<ObjectId>{IdOf("ab"), IdOf("abc")},
                  [&](const ObjectId &id, const absl::Status &status) {
                    if (status.ok()) return absl::OkStatus();
                    EXPECT_THAT(status, StatusIs(absl::StatusCode::kDataLoss));
                    bad.push_back(id);
                    return absl::OkStatus();
                  }),
              IsOk());
  EXPECT_THAT(bad, ElementsAre(IdOf("ab")));
}

TEST_F(StoreTest, KnowsWhatNeedsNoLocatedFile) {
  std::string file = path_ + ".file";
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abc"), IsOk());
  ASSERT_THAT(store_->Locate(file), IsOk());
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abcd", {IdOf("abc")}, "d")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abx", {IdOf("ab")}, "x")), IsOk());
  // By way of its place it would be good.
  ASSERT_THAT(store_->Put(*InMemory("dama")), IsOk());
  ASSERT_THAT(CommitOne(Appended("damage", {IdOf("dama")}, "ge")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(file + "2", "damage"), IsOk());
  ASSERT_THAT(store_->Locate(file + "2"), IsOk());
  Damage(FileOf("objects", "dama"));
  EXPECT_THAT(
      store_->ProveWhole({IdOf("ab"), IdOf("abx"), IdOf("abc"), IdOf("abcd"),
                          IdOf("dama"), IdOf("damage"), IdOf("unknown")},
                         /*dry_run=*/false),
      IsOkAndHolds(UnorderedElementsAre(IdOf("ab"), IdOf("abx"))));

  // One that is whole but could not be read is made readable.
  std::string content = LargeContent();
  ASSERT_THAT(store_->Put(*InMemory(content)), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("hashes", content)), IsOk());
  for (bool dry_run : {true, false}) {
    EXPECT_THAT(store_->ProveWhole({IdOf(content)}, dry_run),
                IsOkAndHolds(UnorderedElementsAre(IdOf(content))));
    EXPECT_EQ(Read(content).ok(), !dry_run);
  }
}

TEST_F(StoreTest, LocatesOnlyARegularFile) {
  EXPECT_THAT(store_->Locate(path_ + "/nothing"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(store_->Locate(path_),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(store_->List(), IsOkAndHolds(testing::IsEmpty()));
}

TEST_F(StoreTest, IsNotMadeAmongOtherFiles) {
  std::string other = path_ + "-other";
  std::string file = other + "/new";
  // With directories that a store has too.
  for (const std::string &directory :
       {other, other + "/objects", other + "/recipes"}) {
    ASSERT_THAT(bedrock::syscalls::mkdir(directory, 0777), IsOk());
  }
  ASSERT_THAT(bedrock::WriteStringToFile(file, "somebody's"), IsOk());
  EXPECT_THAT(Store::Open(other, OurFunctions()),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(Store::Open(other, OurFunctions(), Store::IfMissing::kFail),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(bedrock::ListDirectory(other),
              IsOkAndHolds(UnorderedElementsAre("new", "objects", "recipes")));
  EXPECT_THAT(bedrock::ReadFileToString(file), IsOkAndHolds("somebody's"));
}

TEST_F(StoreTest, IsMadeOnAnEmptyFileSystemAndAfterACrash) {
  std::string other = path_ + "-other";
  std::string marker = other + "/refold-store";
  ASSERT_THAT(bedrock::syscalls::mkdir(other, 0777), IsOk());
  ASSERT_THAT(bedrock::syscalls::mkdir(other + "/lost+found", 0777), IsOk());
  // The marker was not all written, or its bytes did not reach the disk.
  for (const std::string &left :
       {std::string(), std::string("refold st"), std::string(15, '\0')}) {
    ASSERT_THAT(bedrock::WriteStringToFile(marker, left), IsOk());
    EXPECT_THAT(Store::Open(other, OurFunctions()), IsOk());
    EXPECT_THAT(bedrock::ReadFileToString(marker),
                IsOkAndHolds("refold store 4\n"));
    for (std::string_view kind : {"objects", "recipes", "places", "hashes",
                                  "roots", "former", "tried"}) {
      ASSERT_THAT(bedrock::syscalls::rmdir(absl::StrCat(other, "/", kind)),
                  IsOk());
    }
  }
  EXPECT_THAT(Store::Open(other, OurFunctions()), IsOk());
  // Only the marker was, or a copy left out what was empty.
  for (std::string_view part : {"/objects", "/recipes", "/places", "/hashes"}) {
    ASSERT_THAT(bedrock::syscalls::rmdir(absl::StrCat(other, part)), IsOk());
    EXPECT_THAT(Store::Open(other, OurFunctions()), IsOk());
  }
}

TEST_F(StoreTest, AMarkerThatIsNotItsOwnIsLeftAlone) {
  std::string other = path_ + "-other";
  std::string marker = other + "/refold-store";
  ASSERT_THAT(bedrock::syscalls::mkdir(other, 0777), IsOk());
  for (std::string_view text :
       {"refold store 3\n", "refold store 40\n", "somebody's",
        "refold store 4\nand a line that somebody added\n"}) {
    ASSERT_THAT(bedrock::WriteStringToFile(marker, text), IsOk());
    EXPECT_THAT(Store::Open(other, OurFunctions()),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("not one that this version knows")));
    EXPECT_THAT(bedrock::ReadFileToString(marker), IsOkAndHolds(text));
    EXPECT_THAT(bedrock::ListDirectory(other),
                IsOkAndHolds(ElementsAre("refold-store")));
  }
}

TEST_F(StoreTest, IsOpenOnlyOnce) {
  EXPECT_THAT(Store::Open(path_, OurFunctions()),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(StoreTest, AnObjectThatCannotBeReadLeavesNothing) {
  EXPECT_THAT(store_->Put(MemoryBytes("abc", /*bad=*/2)),
              StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_THAT(bedrock::ListDirectory(path_ + "/objects"),
              IsOkAndHolds(ElementsAre()));
  // What it left half written is in nobody's way.
  EXPECT_THAT(store_->Put(*InMemory("abc")), IsOk());
}

TEST_F(StoreTest, VerifyFindsDamageAndPutRepairsIt) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  Damage(FileOf("objects", "abc"));
  EXPECT_THAT(store_->Verify(IdOf("abc")),
              StatusIs(absl::StatusCode::kDataLoss));
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  EXPECT_THAT(store_->Verify(IdOf("abc")), IsOk());
}

TEST_F(StoreTest, MakesAnObjectByItsRecipe) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  Recipe recipe = Appended("abc", {IdOf("ab")}, "c");
  ASSERT_THAT(CommitOne(recipe, InMemory("abc")), IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  recipe.input_sizes = {2};
  recipe.proved_by = "first";
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(recipe));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
  EXPECT_THAT(store_->Verify(IdOf("abc")), IsOk());
}

// No proof: what is opened when is a matter of the whole store, not of a step
// that crux-llvm could follow.
TEST_F(StoreTest, AReadOpensOnlyWhatItNeeds) {
  // Each read is checked, and for that all of a part is read.
  std::string whole;
  std::vector<ObjectId> pieces;
  for (char letter : {'a', 'b', 'c'}) {
    std::string piece(2 * kPartBytes, letter);
    std::string_view half = std::string_view(piece).substr(kPartBytes);
    ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(half)));
    Recipe recipe = Appended(piece, {id, id}, "");
    recipe.function = "keeping";
    ASSERT_THAT(CommitOne(recipe), IsOk());
    pieces.push_back(recipe.object);
    whole += piece;
  }
  ASSERT_THAT(CommitOne(Appended(whole, pieces, "")), IsOk());
  opened_ = 0;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       store_->Get(IdOf(whole)));
  EXPECT_EQ(opened_, 0);
  std::array<uint8_t, 2> room{};
  ASSERT_THAT(bytes->ReadAt(3 * kPartBytes, room), IsOk());
  EXPECT_THAT(room, ElementsAre('b', 'b'));
  EXPECT_EQ(opened_, 1);
  ASSERT_THAT(bytes->ReadAt(2 * kPartBytes - 1, room), IsOk());
  EXPECT_THAT(room, ElementsAre('a', 'b'));
  EXPECT_EQ(opened_, 2);
}

TEST_F(StoreTest, ManyThatNeedOneObjectOpenItOnce) {
  std::string piece(kPartBytes, 'a');
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(piece)));
  Recipe shared = Appended(piece + piece + "counted", {id, id}, "counted");
  ASSERT_THAT(CommitOne(shared), IsOk());
  std::string whole;
  std::vector<ObjectId> pieces;
  for (std::string_view end : {"1", "2", "3"}) {
    std::string one = absl::StrCat(piece, piece, "counted", end);
    ASSERT_THAT(CommitOne(Appended(one, {shared.object}, end)), IsOk());
    pieces.push_back(IdOf(one));
    whole += one;
  }
  ASSERT_THAT(CommitOne(Appended(whole, pieces, "")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       store_->Get(IdOf(whole)));
  appended_ = 0;
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(whole));
  // The three, and what they share.
  EXPECT_EQ(appended_, 4);
}

TEST_F(StoreTest, AnInputHasTheSizeThatTheRecipeSays) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  Recipe recipe = Appended("abc", {IdOf("ab")}, "c");
  // As one of the form before says nothing of it.
  WriteRecipe("abc", recipe);
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
  recipe.size = 4;
  recipe.input_sizes = {3};
  ASSERT_THAT(Reopen(), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("recipes", "abc"),
                                         EncodeRecipe(recipe)),
              IsOk());
  EXPECT_THAT(Read("abc"), StatusIs(absl::StatusCode::kDataLoss,
                                    HasSubstr("2 bytes, not 3")));
}

TEST_F(StoreTest, ARecipeWithOneInputTwiceIsNoCircle) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abab", {IdOf("ab"), IdOf("ab")}, "")),
              IsOk());
  EXPECT_THAT(Read("abab"), IsOkAndHolds("abab"));
}

TEST_F(StoreTest, RefusesARecipeThatMakesOtherBytes) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  // Another byte, another size than it says, and right by its id, but not what
  // the original is.
  EXPECT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "x")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "cd")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c"), InMemory("abd")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(std::nullopt));
}

TEST_F(StoreTest, RefusesARecipeOfAnotherSize) {
  Recipe recipe = Appended("abc", {}, "abc");
  recipe.size = 4;
  EXPECT_THAT(CommitOne(recipe), StatusIs(absl::StatusCode::kDataLoss,
                                          HasSubstr("3 bytes, not 4")));
}

TEST_F(StoreTest, RefusesAFunctionThatLeavesABlockUnread) {
  // Three zeros, as a new block has them.
  Recipe recipe = Appended(std::string(3, '\0'), {}, "");
  recipe.function = "unread";
  EXPECT_THAT(CommitOne(recipe), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, RefusesARecipeThatFitsOnlyADamagedInput) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  Damage(FileOf("objects", "ab"));
  ASSERT_THAT(bedrock::ReadFileToString(FileOf("objects", "ab")),
              IsOkAndHolds("ac"));
  EXPECT_THAT(CommitOne(Appended("acd", {IdOf("ab")}, "d"), InMemory("acd")),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, RefusesARecipeOfAnObjectWhoseStoredBytesDiffer) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  Damage(FileOf("objects", "abc"));
  EXPECT_THAT(CommitOne(Appended("abc", {}, "abc")),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, ANewRecipeTakesThePlaceOfTheOld) {
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  Recipe recipe = Appended("abc", {IdOf("ab")}, "c");
  ASSERT_THAT(CommitOne(recipe), IsOk());
  recipe.input_sizes = {2};
  recipe.proved_by = "first";
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(recipe));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, ACircleThatWasPutThereIsAnError) {
  struct Case {
    std::string function;
    std::string first;
    std::string second;
  };
  // What keeps its work has what it is made from for itself.
  for (const auto &[function, first, second] :
       {Case{"append", "a", "b"}, {"keeping", "c", "d"}}) {
    SCOPED_TRACE(function);
    Recipe recipe = Appended(first, {IdOf(second)}, "");
    recipe.function = function;
    WriteRecipe(first, recipe);
    recipe = Appended(second, {IdOf(first)}, "");
    recipe.function = function;
    WriteRecipe(second, recipe);
    EXPECT_THAT(Read(first),
                StatusIs(absl::StatusCode::kDataLoss, HasSubstr("needs that")));
    std::vector<ObjectId> both = {IdOf(first), IdOf(second)};
    size_t failed = 0;
    ASSERT_THAT(store_->VerifyEach(
                    both,
                    [&](const ObjectId &, const absl::Status &s) {
                      if (s.ok()) return absl::OkStatus();
                      EXPECT_THAT(s, StatusIs(absl::StatusCode::kDataLoss));
                      ++failed;
                      return absl::OkStatus();
                    }),
                IsOk());
    EXPECT_EQ(failed, 2);
    ASSERT_THAT(store_->Put(*InMemory(first)), IsOk());
    EXPECT_THAT(store_->RemoveStored(IdOf(first)),
                StatusIs(absl::StatusCode::kDataLoss, HasSubstr("needs that")));
    EXPECT_THAT(Read(first), IsOkAndHolds(first));
  }
}

// The one before has recipes without the sizes of the inputs, which are opened
// at once. This circle is met only by a read.
TEST_F(StoreTest, AReadThatMeetsACircleIsAnError) {
  using Names = std::array<std::string_view, 3>;
  for (const auto &[function, first, second] :
       {Names{"append", "a", "b"}, {"keeping", "c", "d"}}) {
    SCOPED_TRACE(function);
    Recipe recipe = Appended(first, {IdOf(second)}, "");
    recipe.function = function;
    recipe.input_sizes = {1};
    WriteRecipe(first, recipe);
    recipe.object = IdOf(second);
    recipe.inputs = {IdOf(first)};
    WriteRecipe(second, recipe);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         store_->Get(IdOf(first)));
    // Each finds the other one open.
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> other,
                         store_->Get(IdOf(second)));
    for (const Bytes *one : {bytes.get(), other.get()}) {
      EXPECT_THAT(ReadAll(*one), StatusIs(absl::StatusCode::kDataLoss,
                                          HasSubstr("needs that")));
    }
  }
}

TEST_F(StoreTest, RefusesARecipeWithoutItsInputsOrItsFunction) {
  EXPECT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")),
              StatusIs(absl::StatusCode::kNotFound));
  Recipe recipe = Appended("abc", {}, "abc");
  recipe.version = 2;
  EXPECT_THAT(CommitOne(recipe), StatusIs(absl::StatusCode::kUnimplemented));
}

TEST_F(StoreTest, TakesAPlanAsAWholeOrNotAtAll) {
  ASSERT_THAT(store_->Put(*InMemory("a")), IsOk());
  std::unique_ptr<const Bytes> right = InMemory("abc");
  std::unique_ptr<const Bytes> wrong = InMemory("abd");
  std::vector<Conversion> plan = {
      {.recipe = Appended("ab", {IdOf("a")}, "b"), .original = nullptr},
      {.recipe = Appended("abc", {IdOf("ab")}, "c"), .original = wrong.get()}};
  EXPECT_THAT(store_->Commit(plan), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->FindRecipe(IdOf("ab")), IsOkAndHolds(std::nullopt));

  plan[1].original = right.get();
  ASSERT_THAT(store_->Commit(plan), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, RefusesARecipeThatNeedsWhatItMakes) {
  ASSERT_THAT(store_->Put(*InMemory("a")), IsOk());
  ASSERT_THAT(CommitOne(Appended("a", {IdOf("a")}, "")),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_THAT(store_->Put(*InMemory("")), IsOk());
  ASSERT_THAT(CommitOne(Appended("a", {IdOf("")}, "a")), IsOk());
  EXPECT_THAT(CommitOne(Appended("", {IdOf("a")}, "")),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("needs")));
  // A plan is checked with what it has taken so far.
  std::vector<Conversion> plan = {
      {.recipe = Appended("x", {IdOf("")}, "x"), .original = nullptr},
      {.recipe = Appended("", {IdOf("x")}, ""), .original = nullptr}};
  EXPECT_THAT(store_->Commit(plan),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// It could not be read again.
TEST_F(StoreTest, RefusesARecipeThatIsTooLong) {
  std::string text(kMostRecipeBytes, 'a');
  EXPECT_THAT(
      CommitOne(Appended(text, {}, text)),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("too long")));
  EXPECT_THAT(store_->FindRecipe(IdOf(text)), IsOkAndHolds(std::nullopt));
}

TEST_F(StoreTest, RefusesAPlanWithTwoRecipesOfOneObject) {
  std::vector<Conversion> plan = {
      {.recipe = Appended("x", {}, "x"), .original = nullptr},
      {.recipe = Appended("x", {}, "x"), .original = nullptr}};
  EXPECT_THAT(store_->Commit(plan),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(StoreTest, RemovesBytesThatTheRecipeMakesAndRestoresThem) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());

  ASSERT_THAT(store_->RemoveStored(IdOf("abc")), IsOk());
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));

  ASSERT_THAT(store_->Restore(IdOf("abc")), IsOk());
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));
  EXPECT_THAT(bedrock::ReadFileToString(FileOf("objects", "abc")),
              IsOkAndHolds("abc"));
}

TEST_F(StoreTest, KeepsTheBytesThatTheRecipeNoLongerMakes) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  broken_ = true;
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kDataLoss));
  broken_ = false;
  Damage(FileOf("objects", "ab"));
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, KeepsTheBytesThatDifferFromWhatTheRecipeMakes) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  Damage(FileOf("objects", "abc"));
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));
}

TEST_F(StoreTest, RestoreReplacesDamagedBytes) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  EXPECT_THAT(store_->Restore(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  Damage(FileOf("objects", "abc"));
  ASSERT_THAT(store_->Restore(IdOf("abc")), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, HasNoBytesToRemoveOfAnObjectThatIsNotStored) {
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(StoreTest, DoesNotRestoreOtherBytesUnderTheName) {
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  broken_ = true;
  EXPECT_THAT(store_->Restore(IdOf("abc")),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
}

TEST_F(StoreTest, ADamagedOrMisplacedRecipeIsAnError) {
  ASSERT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  ASSERT_THAT(CommitOne(Appended("xyz", {}, "xyz")), IsOk());
  ASSERT_THAT(bedrock::syscalls::rename(FileOf("recipes", "abc"),
                                        FileOf("recipes", "xyz")),
              IsOk());
  EXPECT_THAT(Read("xyz"), StatusIs(absl::StatusCode::kDataLoss));
  Damage(FileOf("recipes", "xyz"));
  EXPECT_THAT(Read("xyz"), StatusIs(absl::StatusCode::kDataLoss));
}

TEST_F(StoreTest, GivesNoDamagedByte) {
  std::string content = LargeContent();
  for (std::string_view whole :
       {std::string_view("abc"), std::string_view(content)}) {
    ASSERT_THAT(store_->Put(*InMemory(whole)), IsOk());
    // The last byte.
    Damage(FileOf("objects", whole));
    EXPECT_THAT(Read(whole),
                StatusIs(absl::StatusCode::kDataLoss,
                         HasSubstr("its stored bytes are damaged")));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         store_->Get(IdOf(whole)));
    EXPECT_THAT(ReadText(*bytes, whole.size() - 3, 2),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  // The parts before it are whole.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       store_->Get(IdOf(content)));
  EXPECT_THAT(ReadText(*bytes, kPartBytes - 5, kPartBytes + 10),
              IsOkAndHolds(content.substr(kPartBytes - 5, kPartBytes + 10)));
}

// What was read of it before has another size.
TEST_F(StoreTest, AFileThatGrewIsCheckedAgain) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       store_->Get(IdOf("abc")));
  EXPECT_THAT(ReadText(*bytes, 0, 1), IsOkAndHolds("a"));
  std::string file = FileOf("objects", "abc");
  ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abcdefgh"), IsOk());
  ASSERT_OK_AND_ASSIGN(bytes, store_->Get(IdOf("abc")));
  for (size_t offset : {0U, 2U, 3U, 5U}) {
    EXPECT_THAT(ReadText(*bytes, offset, 2),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST_F(StoreTest, AFileThatLostItsBytesIsNotAnEmptyOne) {
  ASSERT_THAT(store_->Put(*InMemory("abc")), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("objects", "abc")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "abc"), ""), IsOk());
  EXPECT_THAT(store_->Get(IdOf("abc")), StatusIs(absl::StatusCode::kDataLoss));
}

// What two versions of refold would do that make other bytes by one recipe.
TEST_F(StoreTest, NamesTheVersionsWhenARecipeMakesOtherBytes) {
  std::string content = LargeContent();
  std::string first = content.substr(0, 100);
  ASSERT_THAT(store_->Put(*InMemory(first)), IsOk());
  ASSERT_THAT(CommitOne(Appended(content, {IdOf(first)}, content.substr(100)),
                        InMemory(content)),
              IsOk());
  broken_ = true;
  version_ = "second";
  ASSERT_THAT(Reopen(), IsOk());
  auto says_which =
      StatusIs(absl::StatusCode::kDataLoss,
               testing::AllOf(HasSubstr(IdOf(content).Hex()),
                              HasSubstr("version 1 of append"),
                              HasSubstr("which refold first proved to make it"),
                              HasSubstr("this is refold second")));
  EXPECT_THAT(Read(content), says_which);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       store_->Get(IdOf(content)));
  EXPECT_THAT(ReadText(*bytes, content.size() - 1, 1), says_which);
  EXPECT_THAT(store_->Verify(IdOf(content)), says_which);
  EXPECT_THAT(store_->Restore(IdOf(content)), says_which);
  EXPECT_THAT(store_->IsStored(IdOf(content)), IsOkAndHolds(false));
}

TEST_F(StoreTest, AReadSaysWhichInputIsDamaged) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  Damage(FileOf("objects", "ab"));
  EXPECT_THAT(Read("abc"),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::AllOf(HasSubstr(IdOf("ab").Hex()),
                                      HasSubstr("stored bytes are damaged"))));
  // One that is shorter now makes an object of another size.
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("objects", "ab")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("objects", "ab"), "a"), IsOk());
  EXPECT_THAT(Read("abc"),
              StatusIs(absl::StatusCode::kDataLoss,
                       testing::AllOf(HasSubstr(IdOf("ab").Hex()),
                                      HasSubstr("stored bytes are damaged"))));
}

TEST_F(StoreTest, VerifyMakesLostHashesAgain) {
  std::string content = LargeContent();
  std::string more = content + "more";
  std::string located = content + "located";
  std::string outside = path_ + ".outside";
  ASSERT_THAT(store_->Put(*InMemory(content)), IsOk());
  ASSERT_THAT(CommitOne(Appended(more, {IdOf(content)}, "more")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(outside, located), IsOk());
  ASSERT_THAT(store_->Locate(outside), IsOk());
  for (const std::string &one : {content, more, located}) {
    std::string file = FileOf("hashes", one);
    ASSERT_OK_AND_ASSIGN(std::string hashes, bedrock::ReadFileToString(file));
    // The last of them are the two under the id.
    ASSERT_NO_FATAL_FAILURE(Damage(file));
    EXPECT_THAT(Read(one), StatusIs(absl::StatusCode::kFailedPrecondition));
    EXPECT_THAT(store_->Verify(IdOf(one)), IsOk());
    EXPECT_THAT(Read(one), IsOkAndHolds(one));

    ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
    EXPECT_THAT(Read(one), StatusIs(absl::StatusCode::kFailedPrecondition,
                                    HasSubstr("until it is verified")));
    EXPECT_THAT(store_->Verify(IdOf(one)), IsOk());
    EXPECT_THAT(bedrock::ReadFileToString(file), IsOkAndHolds(hashes));
  }
  // Never from bytes that are not the object's.
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("hashes", content)), IsOk());
  Damage(FileOf("objects", content));
  EXPECT_THAT(store_->Verify(IdOf(content)),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(bedrock::ReadFileToString(FileOf("hashes", content)),
              StatusIs(absl::StatusCode::kNotFound));
}

// What Free reports, by the id and whether it went well.
MATCHER_P2(IsFreed, object, ok, "") {
  return arg.first == IdOf(object) && arg.second.ok() == ok;
}

class FreeTest : public StoreTest {
 protected:
  // "ab" with the end of `whole` after it.
  absl::Status MakeFrom(std::string_view input, std::string_view whole) {
    return CommitOne(
        Appended(whole, {IdOf(input)}, whole.substr(input.size())));
  }
  absl::Status Put(std::string_view object) {
    return store_->Put(*InMemory(object)).status();
  }
  using Freed = std::vector<std::pair<ObjectId, absl::Status>>;
  absl::StatusOr<Freed> Free() {
    Freed freed;
    RETURN_IF_ERROR(store_->Free(
        [&](const Store::Spare &spare, const absl::Status &status) {
          freed.emplace_back(spare.id, status);
          return absl::OkStatus();
        }));
    return freed;
  }
  std::vector<ObjectId> SpareIds() {
    std::vector<Store::Spare> spares = ValueOrFailure(store_->FindSpare());
    std::vector<ObjectId> ids;
    for (const Store::Spare &spare : spares) ids.push_back(spare.id);
    return ids;
  }
};

TEST_F(FreeTest, WhatNoRootNeedsGoes) {
  for (std::string_view object : {"ab", "cd", "other"}) {
    ASSERT_THAT(Put(object), IsOk());
  }
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("cd", "cde"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  EXPECT_THAT(store_->Roots(),
              IsOkAndHolds(ElementsAre(Root{.object = IdOf("abc")})));
  EXPECT_THAT(SpareIds(),
              UnorderedElementsAre(IdOf("cd"), IdOf("cde"), IdOf("other")));
  EXPECT_THAT(Read("cde"), IsOkAndHolds("cde"));
  EXPECT_THAT(Free(), IsOkAndHolds(UnorderedElementsAre(
                          IsFreed("cd", true), IsFreed("cde", true),
                          IsFreed("other", true))));
  EXPECT_THAT(store_->List(),
              IsOkAndHolds(UnorderedElementsAre(IdOf("ab"), IdOf("abc"))));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));

  EXPECT_THAT(store_->RemoveRoot(IdOf("ab")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(store_->RemoveRoot(IdOf("abc")), IsOk());
  EXPECT_THAT(Free(), IsOkAndHolds(SizeIs(2)));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(store_->AddRoot(IdOf("abc")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(FreeTest, FormerFormsGoOnceTheNewOneIsProved) {
  for (std::string_view object : {"abc", "ab", "a"}) {
    ASSERT_THAT(Put(object), IsOk());
  }
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  // The same once more is no other form.
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  EXPECT_THAT(store_->FindFormer(IdOf("abc")),
              IsOkAndHolds(Optional(Former{
                  .object = IdOf("abc"), .has_bytes = true, .recipe = {}})));
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(SpareIds(), UnorderedElementsAre(IdOf("abc"), IdOf("ab")));

  broken_ = true;
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("abc", false))));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));
  EXPECT_THAT(store_->IsStored(IdOf("ab")), IsOkAndHolds(true));

  broken_ = false;
  EXPECT_THAT(Free(), IsOkAndHolds(UnorderedElementsAre(IsFreed("abc", true),
                                                        IsFreed("ab", true))));
  EXPECT_THAT(store_->List(),
              IsOkAndHolds(UnorderedElementsAre(IdOf("a"), IdOf("abc"))));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
  EXPECT_THAT(store_->FindFormer(IdOf("abc")), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(Free(), IsOkAndHolds(IsEmpty()));
}

TEST_F(FreeTest, BytesThatDoNotMatchTheirIdStay) {
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  Damage(FileOf("objects", "ab"));
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("abc", false))));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(FreeTest, BytesThatWereAskedForStay) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(store_->Restore(IdOf("abc")), IsOk());
  EXPECT_THAT(SpareIds(), IsEmpty());
  EXPECT_THAT(Free(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));

  // Those that a file happens to have were not.
  ASSERT_THAT(store_->RemoveStored(IdOf("abc")), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  EXPECT_THAT(SpareIds(), ElementsAre(IdOf("abc")));
  ASSERT_THAT(store_->Restore(IdOf("abc")), IsOk());
  EXPECT_THAT(SpareIds(), IsEmpty());
}

// A crash came before the recipe.
TEST_F(FreeTest, ANoteWithoutARecipeRemovesNothing) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("ab", true))));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(FreeTest, AFormerRecipeStaysIfThePresentOneIsGone) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  EXPECT_THAT(Free(), IsOkAndHolds(testing::Contains(IsFreed("abc", false))));
  ASSERT_OK_AND_ASSIGN(std::optional<Former> former,
                       store_->FindFormer(IdOf("abc")));
  ASSERT_TRUE(former.has_value() && former->recipe.has_value());
  EXPECT_THAT(former->recipe->inputs, ElementsAre(IdOf("a")));
  EXPECT_THAT(Read("a"), IsOkAndHolds("a"));
}

TEST_F(FreeTest, AFormerRecipeStaysIfTheBytesAreDamaged) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  Damage(FileOf("objects", "abc"));
  EXPECT_THAT(Free(), IsOkAndHolds(testing::Contains(IsFreed("abc", false))));
  ASSERT_OK_AND_ASSIGN(std::optional<Former> former,
                       store_->FindFormer(IdOf("abc")));
  ASSERT_TRUE(former.has_value() && former->recipe.has_value());
  EXPECT_THAT(former->recipe->inputs, ElementsAre(IdOf("a")));
  EXPECT_THAT(Read("a"), IsOkAndHolds("a"));
}

TEST_F(FreeTest, NothingIsMadeToNeedAFileOutside) {
  std::string file = path_ + "-file";
  ASSERT_THAT(bedrock::WriteStringToFile(file, "ab"), IsOk());
  ASSERT_THAT(store_->Locate(file), IsOkAndHolds(IdOf("ab")));
  // Its own bytes do without the file.
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  // So does what it is made from, whatever comes and however often.
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abd"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abd"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abdx"), IsOk());
  ASSERT_THAT(MakeFrom("abdx", "abdxy"), IsOk());
  ASSERT_THAT(MakeFrom("abd", "abdxy"), IsOk());
  ASSERT_THAT(MakeFrom("abdx", "abdxy"), IsOk());
  // This one never did, before it had its own bytes.
  ASSERT_THAT(MakeFrom("ab", "abe"), IsOk());
  ASSERT_THAT(Put("abe"), IsOk());
  for (std::string_view object : {"abc", "abd", "abdxy", "abe"}) {
    ASSERT_THAT(store_->AddRoot(IdOf(object)), IsOk());
  }
  EXPECT_THAT(Free(), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
  for (std::string_view object : {"abc", "abd", "abdxy", "abe"}) {
    EXPECT_THAT(Read(object), IsOkAndHolds(object));
  }
}

TEST_F(FreeTest, WhatAFailedOneNeedsIsProvedToo) {
  for (std::string_view object : {"a", "ab", "abx"}) {
    ASSERT_THAT(Put(object), IsOk());
  }
  ASSERT_THAT(MakeFrom("a", "ab"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abxy"), IsOk());
  ASSERT_THAT(MakeFrom("abx", "abxy"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abxy")), IsOk());
  Damage(FileOf("objects", "abx"));
  Damage(FileOf("objects", "a"));
  EXPECT_THAT(Free(), IsOkAndHolds(UnorderedElementsAre(IsFreed("abxy", false),
                                                        IsFreed("ab", false))));
  EXPECT_THAT(Read("ab"), IsOkAndHolds("ab"));
  EXPECT_THAT(store_->FindFormer(IdOf("abxy")), IsOkAndHolds(Optional(_)));
}

// The file of an object is not read for its recipe.
TEST_F(FreeTest, EachRecipeOnTheWayIsProved) {
  for (std::string_view object : {"a", "abc"}) {
    ASSERT_THAT(Put(object), IsOk());
  }
  std::string file = path_ + "-file";
  ASSERT_THAT(bedrock::WriteStringToFile(file, "ab"), IsOk());
  ASSERT_THAT(store_->Locate(file), IsOk());
  ASSERT_THAT(MakeFrom("a", "ab"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  Damage(FileOf("objects", "a"));
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("abc", false))));
}

TEST_F(StoreTest, PutRepairsWhatHasADamagedRecipe) {
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  Damage(FileOf("recipes", "abc"));
  EXPECT_THAT(Read("abc"), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->Put(*InMemory("abc")), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(std::nullopt));

  // Or a damaged note.
  ASSERT_THAT(CommitOne(Appended("abc", {IdOf("ab")}, "c")), IsOk());
  Damage(FileOf("former", "abc"));
  Damage(FileOf("recipes", "abc"));
  EXPECT_THAT(CommitOne(Appended("abc", {}, "abc")), IsOk());
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));
}

TEST_F(FreeTest, NothingGoesIfItIsNotKnownWhatIsNeeded) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(Put("other"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  for (std::string_view kind : {"recipes", "roots"}) {
    std::string file = FileOf(kind, "abc");
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(file));
    Damage(file);
    EXPECT_THAT(Free(), StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(store_->FindSpare(), StatusIs(absl::StatusCode::kDataLoss));
    ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
    ASSERT_THAT(bedrock::WriteStringToFile(file, bytes), IsOk());
  }
  // Not a manifest, though it is said to be one.
  ASSERT_THAT(store_->AddRoot(IdOf("abc"), /*is_manifest=*/true), IsOk());
  EXPECT_THAT(Free(), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->IsStored(IdOf("other")), IsOkAndHolds(true));
}

TEST_F(FreeTest, UndoGivesBackTheBytesAndNotTheRecipe) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  EXPECT_THAT(store_->Undo(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->Undo(IdOf("abc")), IsOk());
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(store_->FindFormer(IdOf("abc")), IsOkAndHolds(std::nullopt));
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("ab", true))));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(FreeTest, UndoLeavesARecipeWhoseBytesAreDamaged) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  Damage(FileOf("objects", "abc"));
  EXPECT_THAT(store_->Undo(IdOf("abc")), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(store_->FindRecipe(IdOf("abc")),
              IsOkAndHolds(testing::Ne(std::nullopt)));
}

TEST_F(FreeTest, UndoPutsBackTheRecipeBefore) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  // And then the one after it.
  for (std::string_view input : {"a", "ab"}) {
    ASSERT_THAT(store_->Undo(IdOf("abc")), IsOk());
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                         store_->FindRecipe(IdOf("abc")));
    ASSERT_TRUE(recipe.has_value());
    EXPECT_THAT(recipe->inputs, ElementsAre(IdOf(input)));
  }
}

TEST_F(FreeTest, ARecipeWithoutSizesIsTheSameAsOneWithThem) {
  ASSERT_THAT(store_->Put(*InMemory("a")), IsOk());
  ASSERT_THAT(store_->Put(*InMemory("ab")), IsOk());
  Recipe first = Appended("abc", {IdOf("a")}, "bc");
  Recipe second = Appended("abc", {IdOf("ab")}, "c");
  ASSERT_THAT(CommitOne(first), IsOk());
  ASSERT_THAT(CommitOne(second), IsOk());
  // As one of the form before says nothing of them.
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  WriteRecipe("abc", second);
  Former former = {.object = IdOf("abc"), .recipe = first};
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("former", "abc")), IsOk());
  ASSERT_THAT(
      bedrock::WriteStringToFile(FileOf("former", "abc"), EncodeFormer(former)),
      IsOk());
  // It does not take the place of the former one.
  ASSERT_THAT(CommitOne(second), IsOk());
  ASSERT_THAT(store_->Undo(IdOf("abc")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> now,
                       store_->FindRecipe(IdOf("abc")));
  ASSERT_TRUE(now.has_value());
  EXPECT_EQ(now->inputs, first.inputs);
}

TEST_F(FreeTest, UndoMakesNothingNeedAFileOutside) {
  std::string file = testing::TempDir() + "/undone";
  ASSERT_THAT(bedrock::WriteStringToFile(file, "a"), IsOk());
  ASSERT_THAT(store_->Locate(file), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  EXPECT_THAT(store_->Undo(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("needs a file outside")));
}

TEST_F(FreeTest, RemembersWhatWasTried) {
  ASSERT_THAT(Put("abc"), IsOk());
  Tried tried = {.object = IdOf("abc"), .candidates = {}};
  EXPECT_THAT(store_->FindTried(IdOf("abc")), IsOkAndHolds(tried));
  ASSERT_THAT(store_->NoteTried(IdOf("abc"), "one", 1), IsOk());
  ASSERT_THAT(store_->NoteTried(IdOf("abc"), "two", 1), IsOk());
  ASSERT_THAT(store_->NoteTried(IdOf("abc"), "one", 3), IsOk());
  tried.candidates = {{"one", 3}, {"two", 1}};
  EXPECT_THAT(store_->FindTried(IdOf("abc")), IsOkAndHolds(tried));
  Damage(FileOf("tried", "abc"));
  tried.candidates = {};
  EXPECT_THAT(store_->FindTried(IdOf("abc")), IsOkAndHolds(tried));
  // Nobody asked for it.
  ASSERT_THAT(Free(), IsOk());
  EXPECT_FALSE(std::filesystem::exists(FileOf("tried", "abc")));
}

TEST_F(FreeTest, CountsWhatIsKeptOfAnObject) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  EXPECT_THAT(store_->BytesFor(IdOf("abc")), IsOkAndHolds(3));
  EXPECT_THAT(store_->BytesFor(IdOf("x")), IsOkAndHolds(0));
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  EXPECT_THAT(
      store_->BytesFor(IdOf("abc")),
      IsOkAndHolds(std::filesystem::file_size(FileOf("recipes", "abc"))));
  std::string large(kPartBytes + 1, 'a');
  ASSERT_THAT(Put(large), IsOk());
  EXPECT_THAT(store_->BytesFor(IdOf(large)),
              IsOkAndHolds(large.size() + TreeBytes(large.size())));
}

TEST_F(FreeTest, SaysWhichFunctionsAreNeeded) {
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("abc", "abcd"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abx"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abcd")), IsOk());
  EXPECT_THAT(store_->FunctionsInUse(),
              IsOkAndHolds(ElementsAre(Pair(Pair("append", 1), 2))));
  EXPECT_TRUE(store_->Knows("append", 1));
  EXPECT_FALSE(store_->Knows("append", 2));

  Recipe later = Appended("abc", {IdOf("ab")}, "c");
  later.version = 2;
  later.proved_by = "a later one";
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  ASSERT_THAT(
      bedrock::WriteStringToFile(FileOf("recipes", "abc"), EncodeRecipe(later)),
      IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(Read("abcd"),
              StatusIs(absl::StatusCode::kUnimplemented,
                       testing::AllOf(HasSubstr(IdOf("abc").Hex()),
                                      HasSubstr("this refold (first)"),
                                      HasSubstr("version 2 of append"),
                                      HasSubstr("a later one"))));
  EXPECT_THAT(Read("abx"), IsOkAndHolds("abx"));
}

// Until the new one is on the disk there may be nothing else.
TEST_F(FreeTest, AFormerRecipeStaysWhereThePresentOneIsLost) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(Put("ab"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::optional<Former> former,
                       store_->FindFormer(IdOf("abc")));
  ASSERT_THAT(former, Optional(testing::Field(&Former::recipe,
                                              testing::Ne(std::nullopt))));
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  EXPECT_THAT(store_->FindFormer(IdOf("abc")), IsOkAndHolds(former));
}

// What the one before needs is damaged, and the new one does without it.
TEST_F(FreeTest, ADamagedInputOfAFormerRecipeStopsNoNewOne) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(MakeFrom("a", "ab"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "abc")), IsOk());
  ASSERT_THAT(bedrock::syscalls::unlink(FileOf("recipes", "ab")), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(FileOf("recipes", "ab"), "damaged"),
              IsOk());
  EXPECT_THAT(MakeFrom("a", "abc"), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

class ModeTest : public FreeTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(FreeTest::SetUp());
    ASSERT_THAT(Put("ab"), IsOk());
  }
  static Recipe Deep(std::string_view input, std::string_view whole) {
    Recipe recipe = Appended(whole, {IdOf(input)}, whole.substr(input.size()));
    recipe.function = "deep-append";
    return recipe;
  }
  absl::StatusOr<std::string> FunctionThatMakes(std::string_view object) {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe,
                     store_->FindRecipe(IdOf(object)));
    return recipe.has_value() ? recipe->function : "none";
  }
};

TEST_F(StoreTest, KeepsItsLimits) {
  EXPECT_THAT(store_->ReadLimitsFile(), IsOkAndHolds(""));
  ASSERT_THAT(store_->WriteLimitsFile("open 20s\n"), IsOk());
  ASSERT_THAT(store_->WriteLimitsFile("open 3s\n"), IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(store_->ReadLimitsFile(), IsOkAndHolds("open 3s\n"));
  ASSERT_THAT(store_->WriteLimitsFile(std::string(4097, 'x')), IsOk());
  EXPECT_THAT(store_->ReadLimitsFile(),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(ModeTest, IsThatOfTheRootUntilItIsChanged) {
  ObjectId id = IdOf("ab");
  EXPECT_THAT(store_->SetMode(id, Mode::kDeep),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(store_->Roots(), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  EXPECT_THAT(store_->Roots(), IsOkAndHolds(ElementsAre(Root{.object = id})));
  ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  // Asked for once more, without a mode.
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  ASSERT_THAT(Reopen(), IsOk());
  EXPECT_THAT(
      store_->Roots(),
      IsOkAndHolds(ElementsAre(Root{.object = id, .mode = Mode::kDeep})));
  EXPECT_THAT(store_->AskedForNormal(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(store_->AskedForNormal({{id, Mode::kNormal}}),
              IsOkAndHolds(ElementsAre(id)));
  EXPECT_THAT(store_->AskedFor(), IsOkAndHolds(ElementsAre(id)));
  ASSERT_THAT(store_->AddRoot(id, /*is_manifest=*/false, Mode::kNormal),
              IsOk());
  EXPECT_THAT(store_->Roots(), IsOkAndHolds(ElementsAre(Root{.object = id})));
  // Another file with the same bytes does not take it to the deep archive.
  ASSERT_THAT(store_->AddRoot(id, /*is_manifest=*/false, Mode::kDeep), IsOk());
  EXPECT_THAT(store_->ModeOf(id), IsOkAndHolds(Mode::kNormal));
  EXPECT_THAT(store_->ModeOf(IdOf("no root")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(ModeTest, AnObjectIsDeepIfAnythingBelowItIs) {
  ASSERT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  ASSERT_THAT(MakeFrom("abc", "abcd"), IsOk());
  ASSERT_THAT(MakeFrom("ab", "abx"), IsOk());
  EXPECT_THAT(store_->IsDeep(IdOf("ab")), IsOkAndHolds(false));
  EXPECT_THAT(store_->IsDeep(IdOf("abx")), IsOkAndHolds(false));
  EXPECT_THAT(store_->IsDeep(IdOf("abc")), IsOkAndHolds(true));
  EXPECT_THAT(store_->IsDeep(IdOf("abcd")), IsOkAndHolds(true));
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
  // Its own bytes are read, whatever its recipe is.
  ASSERT_THAT(store_->Restore(IdOf("abc")), IsOk());
  EXPECT_THAT(store_->IsDeep(IdOf("abcd")), IsOkAndHolds(false));
}

TEST_F(ModeTest, WhatANormalRootNeedsDoesNotGetDeep) {
  ASSERT_THAT(Put("a"), IsOk());
  ASSERT_THAT(MakeFrom("a", "abc"), IsOk());
  ASSERT_THAT(MakeFrom("abc", "abcde"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abcde")), IsOk());
  // Something deep that also needs it changes nothing.
  ASSERT_THAT(CommitOne(Deep("abc", "abcd")), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abcd"), /*is_manifest=*/false, Mode::kDeep),
              IsOk());
  EXPECT_THAT(FunctionThatMakes("abcd"), IsOkAndHolds("deep-append"));
  EXPECT_THAT(store_->NeededByNormal(),
              IsOkAndHolds(
                  UnorderedElementsAre(IdOf("a"), IdOf("abc"), IdOf("abcde"))));

  EXPECT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("append"));
  // Nor by a recipe that is not deep itself, but of something that is.
  EXPECT_THAT(MakeFrom("abcd", "abcde"), IsOk());
  EXPECT_THAT(store_->IsDeep(IdOf("abcde")), IsOkAndHolds(false));

  // The deep archive takes both.
  ASSERT_THAT(store_->SetMode(IdOf("abcde"), Mode::kDeep), IsOk());
  EXPECT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("deep-append"));
  EXPECT_THAT(MakeFrom("abcd", "abcde"), IsOk());
  EXPECT_THAT(store_->IsDeep(IdOf("abcde")), IsOkAndHolds(true));
  EXPECT_THAT(Read("abcde"), IsOkAndHolds("abcde"));
}

TEST_F(ModeTest, StoredBytesOfANormalRootStay) {
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  EXPECT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("none"));
  EXPECT_THAT(store_->FindFormer(IdOf("abc")), IsOkAndHolds(std::nullopt));
}

TEST_F(ModeTest, ALocatedFileOfANormalRootStays) {
  std::string outside = path_ + ".outside";
  ASSERT_THAT(bedrock::WriteStringToFile(outside, "abc"), IsOk());
  ASSERT_THAT(store_->Locate(outside), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc")), IsOk());
  EXPECT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("none"));

  // It is lost, and better deep than not at all.
  ASSERT_THAT(bedrock::syscalls::unlink(outside), IsOk());
  EXPECT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

// The same where it had a recipe, and what that needs is lost.
TEST_F(ModeTest, WhatIsLostBelowItsRecipeMayGetDeep) {
  std::string outside = path_ + ".outside";
  ASSERT_THAT(bedrock::WriteStringToFile(outside, "a"), IsOk());
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(store_->Locate(outside), IsOk());
  // The store takes no recipe that needs a file outside in place of bytes.
  ASSERT_THAT(MakeFrom("a", "abcd"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abcd")), IsOk());
  ASSERT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
  ASSERT_THAT(bedrock::syscalls::unlink(outside), IsOk());
  ASSERT_THAT(Read("abcd"), testing::Not(IsOk()));

  EXPECT_THAT(CommitOne(Deep("abc", "abcd")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abcd"), IsOkAndHolds("deep-append"));
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
  EXPECT_THAT(Free(), IsOk());
  EXPECT_THAT(Read("abcd"), IsOkAndHolds("abcd"));
}

// The note says whose bytes may go, so it is of no use without them.
TEST_F(ModeTest, FreeRemovesTheNoteOfADeepObjectWithoutBytes) {
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc"), /*is_manifest=*/false, Mode::kDeep),
              IsOk());
  ASSERT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  ASSERT_THAT(store_->SetMode(IdOf("abc"), Mode::kNormal), IsOk());
  EXPECT_THAT(store_->FindFormer(IdOf("abc")),
              IsOkAndHolds(testing::Ne(std::nullopt)));
  EXPECT_THAT(Free(), IsOk());
  EXPECT_THAT(store_->FindFormer(IdOf("abc")), IsOkAndHolds(std::nullopt));
}

// Its bytes are all that lets a normal root read it without a long wait.
TEST_F(ModeTest, FreeAndRemoveStoredKeepTheOnlyFastForm) {
  ASSERT_THAT(Put("abc"), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc"), /*is_manifest=*/false, Mode::kDeep),
              IsOk());
  ASSERT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  EXPECT_THAT(SpareIds(), ElementsAre(IdOf("abc")));

  ASSERT_THAT(store_->SetMode(IdOf("abc"), Mode::kNormal), IsOk());
  EXPECT_THAT(SpareIds(), IsEmpty());
  EXPECT_THAT(Free(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(store_->RemoveStored(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("a normal root needs it")));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(true));

  // Nobody asked for the bytes, so in the deep archive they may still go.
  ASSERT_THAT(store_->SetMode(IdOf("abc"), Mode::kDeep), IsOk());
  EXPECT_THAT(Free(), IsOkAndHolds(ElementsAre(IsFreed("abc", true))));
  EXPECT_THAT(store_->IsStored(IdOf("abc")), IsOkAndHolds(false));
  EXPECT_THAT(Read("abc"), IsOkAndHolds("abc"));
}

TEST_F(ModeTest, UndoDoesNotGoBackToADeepForm) {
  ASSERT_THAT(CommitOne(Deep("ab", "abc")), IsOk());
  ASSERT_THAT(store_->AddRoot(IdOf("abc"), /*is_manifest=*/false, Mode::kDeep),
              IsOk());
  ASSERT_THAT(MakeFrom("ab", "abc"), IsOk());
  ASSERT_THAT(store_->SetMode(IdOf("abc"), Mode::kNormal), IsOk());
  EXPECT_THAT(store_->Undo(IdOf("abc")),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("deep archive")));
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("append"));
  ASSERT_THAT(store_->SetMode(IdOf("abc"), Mode::kDeep), IsOk());
  EXPECT_THAT(store_->Undo(IdOf("abc")), IsOk());
  EXPECT_THAT(FunctionThatMakes("abc"), IsOkAndHolds("deep-append"));
}

}  // namespace
}  // namespace refold
