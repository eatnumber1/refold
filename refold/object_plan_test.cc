// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/object_plan.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/join_function.h"
#include "refold/packed_objects.h"
#include "refold/read_limits.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Lt;
using ::testing::SizeIs;

// An object that is there as long as the plan.
const Bytes &Text(const ObjectPlan &plan, std::string_view text) {
  return plan.scratch().objects().Add(InMemory(text));
}

// Plans `original` as the three bytes from the second on of `kept`.
absl::StatusOr<ObjectId> PlanSlice(ObjectPlan &plan, std::string_view kept,
                                   std::string_view original) {
  ASSIGN_OR_RETURN(ObjectId id, plan.Keep(Text(plan, kept)));
  return plan.Make({.function = plan.scratch().Keep(SliceFunction()),
                    .parameters = SliceParameters(1, 3),
                    .inputs = {id}},
                   Text(plan, original));
}

class ObjectPlanTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "plan"));
    // First, as the functions start a process while there is one thread.
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(scratch_, Scratch::Make(root_, 0));
  }

  std::string root_;
  std::unique_ptr<Scratch> scratch_;
  std::unique_ptr<Store> store_;
};

TEST_F(ObjectPlanTest, SaysWhatItHas) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId bcd, PlanSlice(plan, "abcde", "bcd"));
  ASSERT_OK_AND_ASSIGN(ObjectId kept, IdOf(*InMemory("abcde")));
  uint64_t bytes = 0;
  int made = 0;
  for (const ObjectPlan::Part &part : plan.Parts()) {
    bytes += part.stored_bytes;
    if (part.is_made) ++made;
    EXPECT_EQ(part.id, part.is_made ? bcd : kept);
    EXPECT_EQ(part.inputs,
              part.is_made ? std::vector{kept} : std::vector<ObjectId>());
  }
  EXPECT_THAT(plan.Parts(), SizeIs(2));
  EXPECT_EQ(made, 1);
  EXPECT_EQ(bytes, plan.stored_bytes());
}

TEST_F(ObjectPlanTest, MayTakeAThousandthMoreForWhatCanBeShared) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId id,
                       plan.Keep(Text(plan, std::string(1'001'000, 'a'))));
  EXPECT_TRUE(plan.IsBetterThan(1'001'001));
  EXPECT_FALSE(plan.IsBetterThan(1'001'000));
  ObjectPlan sharable(*scratch_);
  sharable.NoteSharable(id);
  plan.Add(std::move(sharable));
  EXPECT_TRUE(plan.IsBetterThan(1'001'000));
  EXPECT_TRUE(plan.IsBetterThan(1'000'000));
  EXPECT_FALSE(plan.IsBetterThan(999'999));
  EXPECT_FALSE(plan.HasSharableBesides(id));
  ASSERT_OK_AND_ASSIGN(ObjectId other, IdOf(*InMemory("b")));
  EXPECT_TRUE(plan.HasSharableBesides(other));
}

// What takes too long goes, and what only that needed with it. Only the deep
// archive may take any time. No proof: a plan needs a file for what it packs.
TEST_F(ObjectPlanTest, WithinLimitsHasNothingThatTakesTooLongToRead) {
  auto plan_in = [](Scratch &scratch) -> absl::StatusOr<ObjectPlan> {
    ObjectPlan plan(scratch);
    std::string text(100'000, 'a');
    uint64_t size = text.size();
    RETURN_IF_ERROR(plan.Pack(Text(plan, text), std::span(&size, 1)).status());
    RETURN_IF_ERROR(PlanSlice(plan, "abcde", "bcd").status());
    return plan;
  };
  ReadLimits none = {.seconds = 1e-9, .playing_seconds = 1e-9};
  ASSERT_OK_AND_ASSIGN(ObjectId text,
                       IdOf(*InMemory(std::string(100'000, 'a'))));
  ASSERT_OK_AND_ASSIGN(ObjectId bcd, IdOf(*InMemory("bcd")));
  std::array roots = {text, bcd};

  ASSERT_OK_AND_ASSIGN(ObjectPlan plan, plan_in(*scratch_));
  ASSERT_OK_AND_ASSIGN(ObjectPlan same, plan.WithinLimits(roots, {}));
  EXPECT_EQ(same.stored_bytes(), plan.stored_bytes());
  ASSERT_OK_AND_ASSIGN(ObjectPlan fast, plan.WithinLimits(roots, none));
  EXPECT_FALSE(fast.Makes(text));
  EXPECT_TRUE(fast.Has(text));
  // To pass bytes on takes no time worth counting.
  EXPECT_TRUE(fast.Makes(bcd));
  EXPECT_THAT(fast.Parts(), SizeIs(3));
  // What is worth keeping to share stays so.
  plan.NoteSharable(text);
  ASSERT_OK_AND_ASSIGN(ObjectPlan sharable, plan.WithinLimits(roots, none));
  EXPECT_TRUE(sharable.IsBetterThan(sharable.stored_bytes()));
  EXPECT_FALSE(fast.IsBetterThan(fast.stored_bytes()));
  EXPECT_THAT(fast.Try(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> deep_scratch,
                       Scratch::Make(root_, 0, Mode::kDeep));
  ASSERT_OK_AND_ASSIGN(ObjectPlan deep, plan_in(*deep_scratch));
  ASSERT_OK_AND_ASSIGN(ObjectPlan still, deep.WithinLimits(roots, none));
  EXPECT_TRUE(still.Makes(text));
}

TEST_F(ObjectPlanTest, WithinLimitsPacksInShortBlocksFirst) {
  constexpr uint64_t kSize = uint64_t{17} << 20;
  ObjectPlan plan(*scratch_);
  uint64_t size = kSize;
  ASSERT_OK_AND_ASSIGN(
      ObjectId id,
      plan.Pack(Text(plan, std::string(kSize, 'a')), std::span(&size, 1)));
  auto stored = [&](double seconds) -> absl::StatusOr<uint64_t> {
    ASSIGN_OR_RETURN(ObjectPlan fast, plan.WithinLimits(std::span(&id, 1),
                                                        {.seconds = seconds}));
    RETURN_IF_ERROR(fast.Try());
    return fast.stored_bytes();
  };
  // One block of it takes 0.4 s, and one of 8 MiB takes 0.2 s.
  EXPECT_THAT(stored(1), IsOkAndHolds(plan.stored_bytes()));
  EXPECT_THAT(stored(0.3),
              IsOkAndHolds(AllOf(Gt(plan.stored_bytes()), Lt(kSize / 100))));
  EXPECT_THAT(stored(0.1), IsOkAndHolds(kSize));
}

TEST_F(ObjectPlanTest, MakesObjectsOfTwoPlansInOne) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId bcd, PlanSlice(plan, "abcde", "bcd"));
  uint64_t alone = plan.stored_bytes();
  EXPECT_GT(alone, 5);
  // The same again adds nothing.
  EXPECT_THAT(PlanSlice(plan, "abcde", "bcd"), IsOkAndHolds(bcd));
  EXPECT_EQ(plan.stored_bytes(), alone);

  ObjectPlan other(*scratch_);
  EXPECT_THAT(PlanSlice(other, "abcde", "bcd"), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId numbers, PlanSlice(other, "01234", "123"));
  plan.Add(std::move(other));
  EXPECT_EQ(plan.stored_bytes(), 2 * alone);

  EXPECT_THAT(plan.Try(), IsOk());
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(plan.Commit(*store_), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(numbers));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds("123"));
  EXPECT_THAT(store_->IsStored(bcd), IsOkAndHolds(false));
}

// A recipe has a largest size, as all of it is read to open its object. No
// proof: crux-llvm cannot follow a loop over so many parts, nor the hashes.
TEST_F(ObjectPlanTest, MoreThanOneRecipeCanGatherIsGatheredInSections) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId letters, plan.Keep(Text(plan, "ab")));
  ASSERT_OK_AND_ASSIGN(ObjectId numbers, plan.Keep(Text(plan, "0123456789")));
  std::vector<GatheredPart> parts;
  std::string whole;
  for (size_t i = 0; i < kMostGatheredParts; ++i) {
    parts.push_back({.input = 1, .offset = i * i % 7, .size = 1});
    whole += static_cast<char>('0' + i * i % 7);
  }
  parts.push_back({.input = 0, .offset = 1, .size = 1});
  whole += 'b';
  ASSERT_OK_AND_ASSIGN(
      ObjectId id, plan.Gather(parts, {letters, numbers}, Text(plan, whole)));
  EXPECT_THAT(plan.Try(), IsOk());
  std::vector<std::vector<ObjectId>> inputs;
  for (const ObjectPlan::Part &part : plan.Parts()) {
    if (part.is_made && part.id != id) inputs.push_back(part.inputs);
  }
  // Each has only those that it needs.
  EXPECT_THAT(inputs, ElementsAre(ElementsAre(numbers), ElementsAre(letters)));
  ASSERT_THAT(plan.Commit(*store_), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*read));
  EXPECT_TRUE(bytes == whole);
}

// The store adds its version to a recipe.
TEST_F(ObjectPlanTest, TheLongestRecipeOfAPlanIsNotTooLongForTheStore) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId letter, plan.Keep(Text(plan, "a")));
  // With the size of each.
  size_t count = kMostRecipeBytes / (letter.hash.size() + sizeof(uint64_t));
  ObjectId id;
  do {
    ASSERT_GT(--count, 0);
    ASSERT_OK_AND_ASSIGN(
        id, plan.Make({.function = scratch_->Keep(JoinFunction()),
                       .parameters = "",
                       .inputs = std::vector<ObjectId>(count, letter)},
                      Text(plan, std::string(count, 'a'))));
  } while (!plan.Makes(id));

  std::string path = root_ + "/other";
  EXPECT_THAT(Store::Open(path, AllFunctions(root_), Store::IfMissing::kMake,
                          std::string(kMostVersionBytes + 1, 'v')),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<Store> store,
      Store::Open(path, AllFunctions(root_), Store::IfMissing::kMake,
                  std::string(kMostVersionBytes, 'v')));
  EXPECT_THAT(plan.Commit(*store), IsOk());
}

TEST_F(ObjectPlanTest, WhatNeedsATooLongRecipeIsKept) {
  ObjectPlan plan(*scratch_);
  const std::string text = "abc";
  ASSERT_OK_AND_ASSIGN(
      ObjectId id, plan.Make({.function = scratch_->Keep(SliceFunction()),
                              .parameters = std::string(kMostRecipeBytes, 'a'),
                              .inputs = {}},
                             Text(plan, text)));
  EXPECT_TRUE(plan.Has(id));
  EXPECT_FALSE(plan.Makes(id));
  EXPECT_EQ(plan.stored_bytes(), text.size());
}

TEST_F(ObjectPlanTest, AnObjectIsKeptOrMadeButNotBoth) {
  ObjectPlan kept(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId bcd, kept.Keep(Text(kept, "bcd")));
  ObjectPlan made(*scratch_);
  EXPECT_THAT(PlanSlice(made, "abcde", "bcd"), IsOkAndHolds(bcd));
  uint64_t bytes = made.stored_bytes();
  EXPECT_THAT(made.Keep(Text(made, "bcd")), IsOkAndHolds(bcd));
  EXPECT_EQ(made.stored_bytes(), bytes);

  ObjectPlan again(*scratch_);
  EXPECT_THAT(again.Keep(Text(again, "bcd")), IsOk());
  made.Add(std::move(again));
  EXPECT_EQ(made.stored_bytes(), bytes);
  EXPECT_THAT(made.Commit(*store_), IsOk());
  EXPECT_THAT(store_->IsStored(bcd), IsOkAndHolds(false));

  // The recipe is not needed, but what it is made from comes along.
  ObjectPlan other(*scratch_);
  EXPECT_THAT(PlanSlice(other, "abcde", "bcd"), IsOk());
  kept.Add(std::move(other));
  EXPECT_EQ(kept.stored_bytes(), 8);
  EXPECT_THAT(kept.Try(), IsOk());
}

TEST_F(ObjectPlanTest, AWrongPlanIsRefusedByATrialAndByTheStore) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId id, PlanSlice(plan, "abcde", "bcx"));
  EXPECT_THAT(plan.Try(), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_FALSE(plan.Commit(*store_).ok());
  EXPECT_FALSE(store_->Get(id).ok());
}

// A fault in a function costs space, and no file.
TEST_F(ObjectPlanTest, InsteadOfAWrongPlanAnotherIsStored) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId id, PlanSlice(plan, "abcde", "bcx"));
  ObjectPlan instead(*scratch_);
  EXPECT_THAT(instead.Keep(Text(instead, "bcx")), IsOkAndHolds(id));
  absl::Status fault = absl::OkStatus();
  EXPECT_THAT(plan.CommitOr(instead, *store_, fault), IsOk());
  EXPECT_THAT(fault,
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("a fault in")));
  EXPECT_THAT(store_->IsStored(id), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds("bcx"));
}

TEST_F(ObjectPlanTest, InsteadOfARightPlanNoOtherIsStored) {
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId id, PlanSlice(plan, "abcde", "bcd"));
  ObjectPlan instead(*scratch_);
  EXPECT_THAT(instead.Keep(Text(instead, "bcd")), IsOkAndHolds(id));
  absl::Status fault = absl::OkStatus();
  EXPECT_THAT(plan.CommitOr(instead, *store_, fault), IsOk());
  EXPECT_THAT(fault, IsOk());
  EXPECT_THAT(store_->IsStored(id), IsOkAndHolds(false));
}

// An error of the store is no fault of the plan. This store does not know the
// function that the plan needs.
TEST_F(ObjectPlanTest, InsteadOfAPlanThatTheStoreRefusesNoOtherIsStored) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<Store> store,
      Store::Open(root_ + "/other", Functions(JoinFunction())));
  ObjectPlan plan(*scratch_);
  ASSERT_OK_AND_ASSIGN(ObjectId id, PlanSlice(plan, "abcde", "bcd"));
  ObjectPlan instead(*scratch_);
  EXPECT_THAT(instead.Keep(Text(instead, "bcd")), IsOkAndHolds(id));
  absl::Status fault = absl::OkStatus();
  EXPECT_FALSE(plan.CommitOr(instead, *store, fault).ok());
  EXPECT_THAT(fault, IsOk());
  EXPECT_THAT(store->IsStored(id), IsOkAndHolds(false));
}

// Lines with numbers that count, which every kind of packing makes smaller.
std::string Lines(int count) {
  std::string lines;
  for (int i = 0; i < count; ++i) {
    absl::StrAppend(&lines, "Line ", i, " has ", i * i % 1000, " of them.\n");
  }
  return lines;
}

absl::StatusOr<uint64_t> PackedSize(ObjectPlan &plan,
                                    const std::string &content) {
  std::vector<uint64_t> groups = {content.size()};
  RETURN_IF_ERROR(plan.Pack(Text(plan, content), groups).status());
  return plan.stored_bytes();
}

bool HasDeepPart(const ObjectPlan &plan) {
  return absl::c_any_of(plan.Parts(), [](const ObjectPlan::Part &part) {
    return part.is_made_deep;
  });
}

TEST_F(ObjectPlanTest, TheDeepArchivePacksInLess) {
  const std::string content = Lines(500);
  ObjectPlan normal(*scratch_);
  ASSERT_OK_AND_ASSIGN(uint64_t normal_size, PackedSize(normal, content));
  EXPECT_FALSE(HasDeepPart(normal));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                       Scratch::Make(root_, 0, Mode::kDeep));
  ObjectPlan deep(*scratch);
  EXPECT_THAT(PackedSize(deep, content),
              IsOkAndHolds(Lt(normal_size * 8 / 10)));
  EXPECT_TRUE(HasDeepPart(deep));
  EXPECT_THAT(deep.Try(), IsOk());
  EXPECT_THAT(deep.Commit(*store_), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(content)));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(content));
}

// As if the other form had come out larger.
TEST_F(ObjectPlanTest, TheDeepArchiveTakesTheNormalFormIfThatIsLess) {
  const std::string content = Lines(500);
  PackedObjects packed;
  ASSERT_THAT(
      packed.BeginFile(root_,
                       [&](std::string_view function, const ObjectId &)
                           -> absl::StatusOr<std::unique_ptr<const Bytes>> {
                         if (function != "general-deep-pack") return nullptr;
                         return InMemory(std::string(content.size() - 1, 'a'));
                       }),
      IsOk());
  Scratch scratch(packed, 0, Mode::kDeep);
  ObjectPlan deep(scratch);
  ObjectPlan normal(*scratch_);
  ASSERT_OK_AND_ASSIGN(uint64_t normal_size, PackedSize(normal, content));
  EXPECT_THAT(PackedSize(deep, content), IsOkAndHolds(normal_size));
  EXPECT_FALSE(HasDeepPart(deep));
  EXPECT_THAT(deep.Try(), IsOk());
}

TEST_F(ObjectPlanTest, WhatWasPackedForTheDeepArchiveIsNotPackedAgain) {
  PackedObjects packed;
  ASSERT_THAT(
      packed.BeginFile(root_,
                       [](std::string_view, const ObjectId &)
                           -> absl::StatusOr<std::unique_ptr<const Bytes>> {
                         return nullptr;
                       }),
      IsOk());
  Scratch scratch(packed, 0, Mode::kDeep);
  const std::string content = Lines(100);
  ObjectPlan first(scratch);
  ASSERT_OK_AND_ASSIGN(uint64_t size, PackedSize(first, content));
  // Once in each way.
  EXPECT_EQ(packed.packed_bytes(), 2 * content.size());
  ObjectPlan second(scratch);
  EXPECT_THAT(PackedSize(second, content), IsOkAndHolds(size));
  EXPECT_EQ(packed.packed_bytes(), 2 * content.size());
}

}  // namespace
}  // namespace refold
