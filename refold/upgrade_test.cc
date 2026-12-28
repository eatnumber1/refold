// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/upgrade.h"

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
#include "refold/core/join.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/join_function.h"
#include "refold/object_plan.h"
#include "refold/read_limits.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/testonly/disk_recorder.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::SizeIs;

// Bytes that say `name`, and that nothing makes smaller by halves.
std::string Half(std::string_view name) {
  std::string text;
  for (int i = 0; text.size() < 2000; ++i) absl::StrAppend(&text, name, i);
  return text;
}
std::string Twice(std::string_view name) {
  return absl::StrCat(Half(name), Half(name));
}

// An object that is there as long as the plan.
const Bytes &Text(Scratch &scratch, std::string_view text) {
  return scratch.objects().Add(InMemory(text));
}

// Makes an object that has the same bytes twice of one half. If it is wrong, it
// takes that once.
Candidate Halves(uint32_t number, bool is_wrong = false) {
  auto plan = [is_wrong](const Bytes &bytes, Scratch &scratch)
      -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    std::string half = text.substr(0, text.size() / 2);
    if (absl::StrCat(half, half) != text) return std::nullopt;
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId id, made.Keep(Text(scratch, half)));
    RETURN_IF_ERROR(
        made.Make({.function = scratch.Keep(JoinFunction()),
                   .parameters = "",
                   .inputs = is_wrong ? std::vector{id} : std::vector{id, id}},
                  bytes)
            .status());
    return made;
  };
  return {.name = "halves", .number = number, .plan = plan};
}

// Makes an object from so many pieces of it.
Candidate Pieces(std::string_view name, size_t count,
                 bool is_sharable = false) {
  auto plan = [count, is_sharable](const Bytes &bytes, Scratch &scratch)
      -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    ObjectPlan made(scratch);
    std::vector<ObjectId> inputs;
    size_t size = text.size() / count + 1;
    for (size_t at = 0; at < text.size(); at += size) {
      ASSIGN_OR_RETURN(inputs.emplace_back(),
                       made.Keep(Text(scratch, text.substr(at, size))));
    }
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = inputs},
                              bytes)
                        .status());
    if (is_sharable) made.NoteSharable(inputs[0]);
    return made;
  };
  return {.name = std::string(name), .number = 1, .plan = plan};
}

// Half of an object, twice. Only the deep archive may be made so.
class DeepTwice : public Function {
 public:
  std::string_view name() const override { return "deep-twice"; }
  uint32_t version() const override { return 1; }
  bool is_deep() const override { return true; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view /*parameters*/, Inputs inputs) const override {
    if (inputs.size() != 1) return absl::DataLossError("Not one input");
    return Join(std::array{inputs[0], inputs[0]});
  }
};

Candidate DeepHalves() {
  auto plan =
      [](const Bytes &bytes,
         Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    std::string half = text.substr(0, text.size() / 2);
    if (half + half != text) return std::nullopt;
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId id, made.Keep(Text(scratch, half)));
    RETURN_IF_ERROR(
        made.Make({.function = scratch.Keep(std::make_unique<DeepTwice>()),
                   .parameters = "",
                   .inputs = {id}},
                  bytes)
            .status());
    return made;
  };
  return {
      .name = "deep halves", .number = 1, .plan = plan, .mode = Mode::kDeep};
}

// Makes an object that has the same bytes four times of those.
Candidate Quarters() {
  auto plan =
      [](const Bytes &bytes,
         Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId id,
                     made.Keep(Text(scratch, text.substr(0, text.size() / 4))));
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = {id, id, id, id}},
                              bytes)
                        .status());
    return made;
  };
  return {.name = "quarters", .number = 1, .plan = plan};
}

// The same candidate, for one object alone.
Candidate OnlyOf(const std::string &wanted, Candidate candidate) {
  candidate.plan =
      [wanted, plan = candidate.plan](
          const Bytes &bytes,
          Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    if (text != wanted) return std::nullopt;
    return plan(bytes, scratch);
  };
  return candidate;
}

struct Report {
  ObjectId id;
  absl::StatusOr<Upgraded> result;
};

class UpgradeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string root, bedrock::MakeTempDirectory(
                                               testing::TempDir(), "upgrade"));
    root_ = std::filesystem::canonical(root).string();
    Open();
  }
  void Open() {
    store_.reset();
    Functions functions = AllFunctions(root_);
    functions.Add(std::make_unique<DeepTwice>());
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", std::move(functions)));
  }

  ObjectId Ask(const std::string &text) {
    absl::StatusOr<ObjectId> id = store_->Put(*InMemory(text));
    EXPECT_THAT(id, IsOk());
    EXPECT_THAT(store_->AddRoot(*id), IsOk());
    return *id;
  }
  std::string Read(const ObjectId &id) {
    absl::StatusOr<std::unique_ptr<const Bytes>> bytes = store_->Get(id);
    if (!bytes.ok()) return bytes.status().ToString();
    absl::StatusOr<std::string> text = ReadAll(**bytes);
    return text.ok() ? *text : text.status().ToString();
  }
  std::vector<Report> Run(const Candidate &candidate, bool apply = true) {
    std::vector<Report> reports;
    EXPECT_THAT(
        Upgrade(*store_, {candidate}, {.scratch = root_, .apply = apply},
                [&](const ObjectId &id, const absl::StatusOr<Upgraded> &one) {
                  reports.push_back({id, one});
                  return absl::OkStatus();
                }),
        IsOk());
    return reports;
  }
  std::vector<Report> RunAll(const std::vector<Candidate> &candidates,
                             UpgradeOptions options) {
    options.scratch = root_;
    std::vector<Report> reports;
    EXPECT_THAT(
        Upgrade(*store_, candidates, options,
                [&](const ObjectId &id, const absl::StatusOr<Upgraded> &one) {
                  EXPECT_THAT(one, IsOk());
                  reports.push_back({id, one});
                  return absl::OkStatus();
                }),
        IsOk());
    return reports;
  }
  std::string FunctionThatMakes(const ObjectId &id) {
    absl::StatusOr<std::optional<Recipe>> recipe = store_->FindRecipe(id);
    EXPECT_THAT(recipe, IsOk());
    return recipe.ok() && recipe->has_value() ? (*recipe)->function : "none";
  }
  void Free() {
    EXPECT_THAT(store_->Free([](const Store::Spare &, const absl::Status &one) {
      return one;
    }),
                IsOk());
  }
  // Of all objects that the store has anything of.
  uint64_t Size() {
    uint64_t size = 0;
    absl::StatusOr<std::vector<ObjectId>> ids = store_->List();
    EXPECT_THAT(ids, IsOk());
    for (const ObjectId &id : *ids) {
      size += ValueOrFailure(store_->BytesFor(id));
    }
    return size;
  }

  // Has the store make the half, which is not in it, from the whole.
  ObjectId AskForHalfOf(const ObjectId &id, const std::string &half) {
    absl::StatusOr<ObjectId> half_id = IdOf(*InMemory(half));
    EXPECT_THAT(half_id, IsOk());
    Conversion conversion = {
        .recipe = {.object = *half_id,
                   .size = half.size(),
                   .function = std::string(SliceFunction()->name()),
                   .version = SliceFunction()->version(),
                   .parameters = SliceParameters(0, half.size()),
                   .inputs = {id}},
        .original = nullptr};
    EXPECT_THAT(store_->Commit(std::span(&conversion, 1)), IsOk());
    EXPECT_THAT(store_->AddRoot(*half_id), IsOk());
    return *half_id;
  }
  void StopEverywhere(const ObjectId &id,
                      const std::map<ObjectId, std::string> &asked_for);

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(UpgradeTest, TakesASmallerFormAndSaysHowMuchItSaves) {
  std::string text = Twice("a");
  ObjectId id = Ask(text);
  Ask(Half("b"));
  uint64_t before = Size();
  EXPECT_THAT(FindUntried(*store_, {Halves(1)}), IsOkAndHolds(SizeIs(2)));

  std::vector<Report> tried = Run(Halves(1), /*apply=*/false);
  ASSERT_THAT(tried, SizeIs(2));
  uint64_t would_save = 0;
  for (const Report &one : tried) {
    ASSERT_THAT(one.result, IsOk());
    if (one.id == id) would_save = one.result->saved;
    if (one.id != id) EXPECT_EQ(one.result->saved, 0);
  }
  EXPECT_GT(would_save, 1500);
  EXPECT_THAT(store_->FindRecipe(id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(store_->FindTried(id),
              IsOkAndHolds(Tried{.object = id, .candidates = {}}));
  EXPECT_THAT(store_->List(), IsOkAndHolds(SizeIs(2)));

  for (const Report &one : Run(Halves(1))) {
    ASSERT_THAT(one.result, IsOk());
    EXPECT_EQ(one.result->saved, one.id == id ? would_save : 0);
    EXPECT_EQ(one.result->candidate, one.id == id ? "halves" : "");
  }
  EXPECT_EQ(Read(id), text);
  Free();
  EXPECT_EQ(Read(id), text);
  EXPECT_EQ(Size(), before - would_save);
}

TEST_F(UpgradeTest, TriesNothingTwiceButWithABetterCandidate) {
  ObjectId id = Ask(Twice("a"));
  EXPECT_THAT(Run(Halves(1)), SizeIs(1));
  // The half was part of the plan.
  EXPECT_THAT(FindUntried(*store_, {Halves(1)}), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(Run(Halves(1)), IsEmpty());
  EXPECT_THAT(FindUntried(*store_, {Halves(2)}), IsOkAndHolds(SizeIs(2)));
  // It finds the same form, and then has to look at the half by itself.
  std::vector<Report> again = Run(Halves(2));
  ASSERT_THAT(again, SizeIs(2));
  EXPECT_EQ(again[0].id, id);
  for (const Report &one : again) {
    ASSERT_THAT(one.result, IsOk());
    EXPECT_EQ(one.result->saved, 0);
  }
  EXPECT_THAT(FindUntried(*store_, {Halves(2)}), IsOkAndHolds(IsEmpty()));
}

TEST_F(UpgradeTest, TakesApartWhatIsStoredWholeForWhatCanBeShared) {
  std::string text;
  for (int i = 0; text.size() < 1'000'000; ++i) absl::StrAppend(&text, i, " ");
  ObjectId large = Ask(text);
  ObjectId small = Ask(Half("b"));
  EXPECT_THAT(Run(Pieces("other", 2)), SizeIs(2));
  EXPECT_THAT(store_->FindRecipe(large), IsOkAndHolds(std::nullopt));
  uint64_t before = Size();
  for (bool apply : {false, true}) {
    for (const Report &one : Run(Pieces("pieces", 2, true), apply)) {
      ASSERT_THAT(one.result, IsOk());
      EXPECT_EQ(one.result->saved, 0);
      // For the small one the recipe is more than a thousandth.
      EXPECT_EQ(one.result->candidate, one.id == large ? "pieces" : "");
      if (one.id == large) {
        EXPECT_GT(one.result->added, 0);
        EXPECT_LE(one.result->added, 1000);
        if (apply) before += one.result->added;
      } else {
        EXPECT_EQ(one.result->added, 0);
      }
    }
  }
  Free();
  EXPECT_EQ(Size(), before);
  EXPECT_THAT(store_->FindRecipe(small), IsOkAndHolds(std::nullopt));
  EXPECT_EQ(Read(large), text);
  // It is not taken apart in one more way.
  for (const Report &one : Run(Pieces("more pieces", 3, true))) {
    ASSERT_THAT(one.result, IsOk());
    if (one.id == large) EXPECT_EQ(one.result->candidate, "");
  }
}

TEST_F(UpgradeTest, PrefersToSaveOverWhatCanBeShared) {
  std::string half = std::string(1'000'000, 'a') + "b";
  ObjectId id = Ask(half + half);
  const Candidate kPieces = Pieces("pieces", 3, true);
  for (const std::vector<Candidate> &candidates :
       {std::vector{kPieces, Halves(1)}, std::vector{Halves(1), kPieces}}) {
    std::vector<Upgraded> results;
    ASSERT_THAT(Upgrade(*store_, candidates, {.scratch = root_},
                        [&](const ObjectId &one,
                            const absl::StatusOr<Upgraded> &result) {
                          if (one == id && result.ok()) {
                            results.push_back(*result);
                          }
                          return result.status();
                        }),
                IsOk());
    ASSERT_THAT(results, SizeIs(1));
    EXPECT_EQ(results[0].candidate, "halves");
    EXPECT_GT(results[0].saved, 990'000);
    EXPECT_EQ(results[0].added, 0);
  }
}

TEST_F(UpgradeTest, CountsWhatIsSharedOnce) {
  // The half stays for its own sake.
  ObjectId id = Ask(Twice("a"));
  Ask(Half("a"));
  uint64_t before = Size();
  uint64_t saved = 0;
  for (const Report &one : Run(Halves(1))) saved += one.result->saved;
  EXPECT_GT(saved, 3500);
  Free();
  EXPECT_EQ(Size(), before - saved);

  // The object is made of something else that another needs too, so that a new
  // form of it alone saves nothing.
  std::string text = Twice("b");
  std::string first = text.substr(0, 10);
  std::string rest = text.substr(10);
  std::vector<Conversion> plan;
  for (const std::string &whole : {text, text + first}) {
    std::vector<ObjectId> inputs;
    for (const std::string &part : whole == text
                                       ? std::vector{first, rest}
                                       : std::vector{first, rest, first}) {
      ASSERT_OK_AND_ASSIGN(inputs.emplace_back(), store_->Put(*InMemory(part)));
    }
    ASSERT_OK_AND_ASSIGN(ObjectId made, IdOf(*InMemory(whole)));
    plan.push_back({.recipe = {.object = made,
                               .size = whole.size(),
                               .function = "join",
                               .version = 1,
                               .parameters = "",
                               .inputs = inputs},
                    .original = nullptr});
  }
  ASSERT_THAT(store_->Commit(plan), IsOk());
  for (const Conversion &one : plan) {
    ASSERT_THAT(store_->AddRoot(one.recipe.object), IsOk());
  }
  for (const Report &one : Run(Halves(1))) {
    ASSERT_THAT(one.result, IsOk());
    EXPECT_EQ(one.result->saved, 0);
  }
  EXPECT_EQ(Read(id), Twice("a"));
}

TEST_F(UpgradeTest, CountsWhatWasRestored) {
  std::string text = Twice("a");
  ObjectId id = Ask(text);
  Run(Halves(1));
  Free();
  ASSERT_THAT(store_->Restore(id), IsOk());
  uint64_t before = Size();
  // The same form again, and another. Neither takes the bytes away.
  Candidate thirds = Pieces("thirds", 3);
  for (const Candidate &candidate : {Halves(2), thirds}) {
    for (const Report &one : Run(candidate)) {
      ASSERT_THAT(one.result, IsOk());
      EXPECT_EQ(one.result->saved, 0);
    }
    Free();
    EXPECT_EQ(Size(), before);
  }
  EXPECT_EQ(Read(id), text);
}

// The plan of the whole has a better form of a part, and is not taken.
TEST_F(UpgradeTest, TriesAPartOfAFormThatWasNotTaken) {
  std::string part = Twice("a");
  std::string rest = Half("b");
  Candidate candidate = {
      .name = "one",
      .number = 1,
      .plan = [&](const Bytes &bytes, Scratch &scratch)
          -> absl::StatusOr<std::optional<ObjectPlan>> {
        ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
        if (text != part + rest) return Halves(1).plan(bytes, scratch);
        ObjectPlan made(scratch);
        std::string half = part.substr(0, part.size() / 2);
        ASSIGN_OR_RETURN(ObjectId id, made.Keep(Text(scratch, half)));
        ASSIGN_OR_RETURN(ObjectId both,
                         made.Make({.function = scratch.Keep(JoinFunction()),
                                    .parameters = "",
                                    .inputs = {id, id}},
                                   Text(scratch, part)));
        // In two pieces, though the store needs the rest as a whole.
        ASSIGN_OR_RETURN(ObjectId first,
                         made.Keep(Text(scratch, rest.substr(0, 1000))));
        ASSIGN_OR_RETURN(ObjectId second,
                         made.Keep(Text(scratch, rest.substr(1000))));
        RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                                   .parameters = "",
                                   .inputs = {both, first, second}},
                                  bytes)
                            .status());
        return made;
      }};
  Ask(part);
  Ask(rest);
  ASSERT_OK_AND_ASSIGN(ObjectId a, IdOf(*InMemory(part)));
  ASSERT_OK_AND_ASSIGN(ObjectId b, IdOf(*InMemory(rest)));
  ASSERT_OK_AND_ASSIGN(ObjectId whole, IdOf(*InMemory(part + rest)));
  Conversion conversion = {.recipe = {.object = whole,
                                      .size = part.size() + rest.size(),
                                      .function = "join",
                                      .version = 1,
                                      .parameters = "",
                                      .inputs = {a, b}},
                           .original = nullptr};
  ASSERT_THAT(store_->Commit(std::span(&conversion, 1)), IsOk());
  ASSERT_THAT(store_->AddRoot(whole), IsOk());
  uint64_t before = Size();
  uint64_t saved = 0;
  for (const Report &one : Run(candidate)) {
    ASSERT_THAT(one.result, IsOk());
    if (one.id == whole) EXPECT_EQ(one.result->saved, 0);
    saved += one.result->saved;
  }
  EXPECT_GT(saved, 1500);
  Free();
  EXPECT_EQ(Size(), before - saved);
}

TEST_F(UpgradeTest, OnlyTheDeepArchiveGetsDeepForms) {
  ObjectId normal = Ask(Twice("a"));
  ObjectId deep = Ask(Twice("b"));
  const std::vector<Candidate> kCandidates = {DeepHalves()};
  EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(RunAll(kCandidates, {.apply = true}), IsEmpty());

  // What it would save is known before the mode is changed.
  UpgradeOptions as_deep = {.roots = {deep}, .modes = {{deep, Mode::kDeep}}};
  EXPECT_THAT(FindUntried(*store_, kCandidates, as_deep),
              IsOkAndHolds(SizeIs(1)));
  std::vector<Report> tried = RunAll(kCandidates, as_deep);
  ASSERT_THAT(tried, SizeIs(1));
  EXPECT_EQ(tried[0].id, deep);
  EXPECT_GT(tried[0].result->saved, 1500);
  EXPECT_EQ(FunctionThatMakes(deep), "none");

  uint64_t before = Size();
  ASSERT_THAT(store_->SetMode(deep, Mode::kDeep), IsOk());
  std::vector<Report> taken = RunAll(kCandidates, {.apply = true});
  ASSERT_THAT(taken, SizeIs(1));
  EXPECT_EQ(taken[0].result->saved, tried[0].result->saved);
  EXPECT_EQ(FunctionThatMakes(deep), "deep-twice");
  EXPECT_EQ(FunctionThatMakes(normal), "none");
  Free();
  EXPECT_EQ(Size(), before - taken[0].result->saved);
  EXPECT_EQ(Read(deep), Twice("b"));
}

TEST_F(UpgradeTest, WhatANormalRootNeedsGetsOutOfTheDeepArchive) {
  // One has a normal form too, and the other has none.
  ObjectId twice = Ask(Twice("a"));
  ObjectId other = Ask(Twice("b"));
  const std::vector<Candidate> kDeep = {DeepHalves()};
  const std::vector<Candidate> kAll = {OnlyOf(Twice("a"), Halves(1)),
                                       DeepHalves()};
  for (const ObjectId &id : {twice, other}) {
    ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  }
  RunAll(kDeep, {.apply = true});
  Free();
  // Both were tried with all there is, and are to stay deep.
  RunAll(kAll, {.apply = true});
  EXPECT_THAT(FindUntried(*store_, kAll), IsOkAndHolds(IsEmpty()));
  for (const ObjectId &id : {twice, other}) {
    EXPECT_EQ(FunctionThatMakes(id), "deep-twice");
    ASSERT_THAT(store_->SetMode(id, Mode::kNormal), IsOk());
  }
  uint64_t before = Size();

  EXPECT_THAT(FindUntried(*store_, kAll), IsOkAndHolds(SizeIs(2)));
  int64_t change = 0;
  for (const Report &one : RunAll(kAll, {.apply = true})) {
    change += static_cast<int64_t>(one.result->added) -
              static_cast<int64_t>(one.result->saved);
    if (one.id == twice) EXPECT_EQ(one.result->candidate, "halves");
    if (one.id == other) {
      EXPECT_EQ(one.result->candidate, "");
      EXPECT_GT(one.result->added, 1500);
    }
  }
  EXPECT_THAT(FindUntried(*store_, kAll), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(FunctionThatMakes(twice), "join");
  EXPECT_EQ(FunctionThatMakes(other), "none");
  for (const ObjectId &id : {twice, other}) {
    EXPECT_THAT(store_->IsDeep(id), IsOkAndHolds(false));
  }
  Free();
  for (const ObjectId &id : {twice, other}) {
    EXPECT_THAT(store_->IsDeep(id), IsOkAndHolds(false));
  }
  EXPECT_EQ(Read(twice), Twice("a"));
  EXPECT_EQ(Read(other), Twice("b"));
  EXPECT_EQ(static_cast<int64_t>(Size()),
            static_cast<int64_t>(before) + change);
}

// What was tried before it left is tried again.
TEST_F(UpgradeTest, GoesBackIntoTheDeepArchive) {
  ObjectId id = Ask(Twice("a"));
  const std::vector<Candidate> kCandidates = {DeepHalves()};
  auto run_as = [&](Mode mode) {
    EXPECT_THAT(store_->SetMode(id, mode), IsOk());
    std::vector<Report> reports = RunAll(kCandidates, {.apply = true});
    Free();
    EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
    EXPECT_EQ(Read(id), Twice("a"));
    return reports;
  };
  run_as(Mode::kDeep);
  const uint64_t kDeep = Size();
  for (int i = 0; i < 2; ++i) {
    run_as(Mode::kNormal);
    EXPECT_EQ(FunctionThatMakes(id), "none");
    EXPECT_GT(Size(), kDeep + 1500);
    EXPECT_THAT(run_as(Mode::kDeep), SizeIs(1));
    EXPECT_EQ(FunctionThatMakes(id), "deep-twice");
    EXPECT_EQ(Size(), kDeep);
  }
}

// The new form is made from what the store has, and that from something that
// only the deep archive needed until then.
TEST_F(UpgradeTest, WhatIsBelowANewFormOfANormalRootDoesNotGetDeep) {
  const std::string kQuarter = Twice("a");
  const std::string kHalf = kQuarter + kQuarter;
  const std::string kWhole = kHalf + kHalf;
  ObjectId half = Ask(kHalf);
  RunAll({OnlyOf(kHalf, Halves(1))}, {.apply = true});
  Free();
  ASSERT_EQ(FunctionThatMakes(half), "join");
  ASSERT_THAT(store_->SetMode(half, Mode::kDeep), IsOk());
  ObjectId whole = Ask(kWhole);
  const std::vector<Candidate> kCandidates = {OnlyOf(kWhole, Halves(1)),
                                              OnlyOf(kQuarter, DeepHalves())};

  uint64_t before = Size();
  auto run = [&](bool apply) {
    uint64_t saved = 0;
    for (const Report &one : RunAll(kCandidates, {.apply = apply})) {
      saved += one.result->saved - one.result->added;
    }
    return saved;
  };
  uint64_t saved = run(false);
  EXPECT_EQ(run(true), saved);
  EXPECT_EQ(FunctionThatMakes(whole), "join");
  EXPECT_THAT(store_->IsDeep(whole), IsOkAndHolds(false));
  EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
  Free();
  EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
  EXPECT_EQ(Size(), before - saved);
  EXPECT_EQ(Read(whole), kWhole);
}

// Only what it is made from is deep. Another normal form, which did not save
// enough while that was so, is then the smallest.
TEST_F(UpgradeTest, TriesAgainWhatIsMadeFromSomethingDeep) {
  const std::string kPart = Twice("a");
  const std::string kWhole = kPart + kPart;
  ObjectId whole = Ask(kWhole);
  ASSERT_THAT(store_->SetMode(whole, Mode::kDeep), IsOk());
  // The part is an object of the store from the second time on.
  for (int i = 0; i < 2; ++i) {
    RunAll({OnlyOf(kWhole, Halves(1)), OnlyOf(kPart, DeepHalves())},
           {.apply = true});
  }
  const std::vector<Candidate> kAll = {OnlyOf(kWhole, Halves(1)),
                                       OnlyOf(kPart, DeepHalves()),
                                       OnlyOf(kWhole, Quarters())};
  RunAll(kAll, {.apply = true});
  Free();
  EXPECT_THAT(FindUntried(*store_, kAll), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(store_->IsDeep(whole), IsOkAndHolds(true));

  ASSERT_THAT(store_->SetMode(whole, Mode::kNormal), IsOk());
  RunAll(kAll, {.apply = true});
  Free();
  EXPECT_THAT(store_->IsDeep(whole), IsOkAndHolds(false));
  EXPECT_THAT(FindUntried(*store_, kAll), IsOkAndHolds(IsEmpty()));
  EXPECT_LT(Size(), Half("a").size() + 1000);
  EXPECT_EQ(Read(whole), kWhole);
}

// A candidate may say that an object is best stored as it is.
TEST_F(UpgradeTest, LeavesTheDeepArchiveByAPlanThatOnlyKeepsIt) {
  ObjectId id = Ask(Twice("a"));
  Candidate keep = {.name = "keep",
                    .number = 1,
                    .plan = [](const Bytes &bytes, Scratch &scratch)
                        -> absl::StatusOr<std::optional<ObjectPlan>> {
                      ObjectPlan made(scratch);
                      RETURN_IF_ERROR(made.Keep(bytes).status());
                      return made;
                    }};
  const std::vector<Candidate> kCandidates = {keep, DeepHalves()};
  ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  RunAll(kCandidates, {.apply = true});
  Free();
  ASSERT_EQ(FunctionThatMakes(id), "deep-twice");
  uint64_t before = Size();

  ASSERT_THAT(store_->SetMode(id, Mode::kNormal), IsOk());
  std::vector<Report> reports = RunAll(kCandidates, {.apply = true});
  ASSERT_THAT(reports, SizeIs(1));
  EXPECT_GT(reports[0].result->added, 1500);
  EXPECT_EQ(FunctionThatMakes(id), "none");
  EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
  Free();
  EXPECT_EQ(Size(), before + reports[0].result->added);
  EXPECT_THAT(store_->List(), IsOkAndHolds(testing::ElementsAre(id)));
}

// For a normal root its bytes are stored too. So the form that is made from
// what that is made from is smaller, though its recipe is longer.
TEST_F(UpgradeTest, CountsTheBytesOfADeepPartOfANormalRoot) {
  ObjectId part = Ask(Twice("a"));
  ASSERT_THAT(store_->SetMode(part, Mode::kDeep), IsOk());
  RunAll({DeepHalves()}, {.apply = true});
  Free();
  const std::string kWhole = Twice("a") + Twice("a");
  ObjectId whole = Ask(kWhole);
  uint64_t before = Size();
  std::vector<Report> reports = RunAll(
      {OnlyOf(kWhole, Halves(1)), OnlyOf(kWhole, Quarters())}, {.apply = true});
  uint64_t saved = 0;
  for (const Report &one : reports) {
    saved += one.result->saved - one.result->added;
    if (one.id == whole) EXPECT_EQ(one.result->candidate, "quarters");
  }
  Free();
  EXPECT_EQ(Size(), before - saved);
  EXPECT_THAT(store_->IsDeep(whole), IsOkAndHolds(false));
  EXPECT_EQ(FunctionThatMakes(part), "deep-twice");
  EXPECT_EQ(Read(whole), kWhole);
}

// All are made from the same bytes of it, which the store has once.
TEST_F(UpgradeTest, NormalRootsShareTheBytesOfADeepPart) {
  ObjectId part = Ask(Twice("a"));
  ASSERT_THAT(store_->SetMode(part, Mode::kDeep), IsOk());
  RunAll({DeepHalves()}, {.apply = true});
  Free();
  Candidate from_part = Halves(1);
  from_part.plan =
      [](const Bytes &bytes,
         Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    const std::string kPart = Twice("a");
    if (!text.starts_with(kPart + kPart)) return std::nullopt;
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId first, made.Keep(Text(scratch, kPart)));
    ASSIGN_OR_RETURN(ObjectId rest,
                     made.Keep(Text(scratch, text.substr(2 * kPart.size()))));
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = {first, first, rest}},
                              bytes)
                        .status());
    return made;
  };
  // Roots have their turns in the order of their ids: the part is the last.
  for (int i = 0, asked = 0; asked < 3; ++i) {
    std::string text = Twice("a") + Twice("a") + Half(absl::StrCat("b", i));
    ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(text)));
    if (part < id) continue;
    Ask(text);
    ++asked;
  }
  uint64_t before = Size();
  std::vector<Report> reports = RunAll({from_part}, {.apply = true});
  uint64_t saved = 0;
  std::vector<uint64_t> each;
  for (const Report &one : reports) {
    saved += one.result->saved - one.result->added;
    if (one.id != part) each.push_back(one.result->saved);
  }
  // Only the first of them adds the bytes of the part.
  ASSERT_THAT(each, SizeIs(3));
  EXPECT_GT(each[1], each[0] + 3500);
  EXPECT_GT(each[2], each[0] + 3500);
  Free();
  EXPECT_EQ(Size(), before - saved);
}

// The large one stays in the deep archive, and the small one is stored.
TEST_F(UpgradeTest, ASmallNormalPartDoesNotExpandALargeDeepObject) {
  for (bool has_plan : {false, true}) {
    std::string name = has_plan ? "a" : "b";
    ObjectId whole = Ask(Twice(name));
    const std::string kSmall = Twice(name).substr(0, 600);
    ObjectId small = AskForHalfOf(whole, kSmall);
    for (const ObjectId &id : {whole, small}) {
      ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
    }
    std::vector<Candidate> candidates = {DeepHalves()};
    if (has_plan) {
      candidates.push_back({.name = "keep",
                            .number = 1,
                            .plan = [](const Bytes &bytes, Scratch &scratch)
                                -> absl::StatusOr<std::optional<ObjectPlan>> {
                              ObjectPlan made(scratch);
                              RETURN_IF_ERROR(made.Keep(bytes).status());
                              return made;
                            }});
    }
    RunAll(candidates, {.apply = true});
    Free();
    ASSERT_EQ(FunctionThatMakes(whole), "deep-twice");
    ASSERT_EQ(FunctionThatMakes(small), "slice");
    ASSERT_THAT(store_->SetMode(small, Mode::kNormal), IsOk());
    uint64_t before = Size();
    std::vector<Report> reports = RunAll(candidates, {.apply = true});
    // The half of the large one may be new, and is tried then.
    int64_t added = 0;
    for (const Report &one : reports) {
      if (one.id != small) EXPECT_EQ(one.result->added, 0);
      added += static_cast<int64_t>(one.result->added) -
               static_cast<int64_t>(one.result->saved);
    }
    Free();
    EXPECT_EQ(FunctionThatMakes(whole), "deep-twice");
    EXPECT_EQ(FunctionThatMakes(small), "none");
    EXPECT_EQ(static_cast<int64_t>(Size()),
              static_cast<int64_t>(before) + added);
    EXPECT_LT(added, 700);
    EXPECT_THAT(FindUntried(*store_, candidates), IsOkAndHolds(IsEmpty()));
    EXPECT_EQ(Read(small), kSmall);
    EXPECT_EQ(Read(whole), Twice(name));
  }
}

// Many small ones together would take more than the large one.
// That is so with a form for each that is smaller than the large one, too.
TEST_F(UpgradeTest, ManyNormalPartsAreMadeFromTheBytesOfADeepObject) {
  const std::string kWhole = Twice("a");
  const std::vector<Candidate> kCandidates = {Pieces("pieces", 2),
                                              DeepHalves()};
  ObjectId whole = Ask(kWhole);
  ASSERT_THAT(store_->SetMode(whole, Mode::kDeep), IsOk());
  std::map<ObjectId, std::string> parts;
  for (size_t size = 800; size < 1400; size += 50) {
    std::string part = kWhole.substr(0, size);
    parts.emplace(AskForHalfOf(whole, part), part);
  }
  for (const auto &[id, text] : parts) {
    ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  }
  RunAll(kCandidates, {.apply = true});
  Free();
  ASSERT_EQ(FunctionThatMakes(whole), "deep-twice");
  for (const auto &[id, text] : parts) {
    ASSERT_THAT(store_->SetMode(id, Mode::kNormal), IsOk());
  }
  uint64_t before = Size();
  int64_t added = 0;
  for (const Report &one : RunAll(kCandidates, {.apply = true})) {
    added += static_cast<int64_t>(one.result->added) -
             static_cast<int64_t>(one.result->saved);
  }
  Free();
  EXPECT_LT(added, 3000);
  EXPECT_EQ(static_cast<int64_t>(Size()), static_cast<int64_t>(before) + added);
  EXPECT_EQ(FunctionThatMakes(whole), "none");
  EXPECT_THAT(FindUntried(*store_, kCandidates), IsOkAndHolds(IsEmpty()));
  for (const auto &[id, text] : parts) {
    EXPECT_EQ(FunctionThatMakes(id), "slice");
    EXPECT_THAT(store_->IsDeep(id), IsOkAndHolds(false));
    EXPECT_EQ(Read(id), text);
  }
}

// With only one, its own form is weighed against the whole large one.
TEST_F(UpgradeTest, ANormalPartWithASmallFormDoesNotExpandADeepObject) {
  const std::string kWhole = Twice("a");
  ObjectId whole = Ask(kWhole);
  // Half of it is there, so its form takes less than the large one grows by.
  const std::string kPart = kWhole.substr(0, 3000);
  ObjectId part = AskForHalfOf(whole, kPart);
  for (const ObjectId &id : {whole, part}) {
    ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
  }
  Candidate small = Halves(1);
  small.plan =
      [kPart](const Bytes &bytes,
              Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    if (text != kPart) return std::nullopt;
    ObjectPlan made(scratch);
    const std::string kHalf = Half("a");
    ASSIGN_OR_RETURN(ObjectId half, made.Keep(Text(scratch, kHalf)));
    ASSIGN_OR_RETURN(ObjectId rest,
                     made.Keep(Text(scratch, text.substr(kHalf.size()))));
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = {half, rest}},
                              bytes)
                        .status());
    return made;
  };
  RunAll({DeepHalves()}, {.apply = true});
  Free();
  ASSERT_EQ(FunctionThatMakes(whole), "deep-twice");
  ASSERT_THAT(store_->SetMode(part, Mode::kNormal), IsOk());
  uint64_t before = Size();
  int64_t added = 0;
  for (const Report &one : RunAll({small, DeepHalves()}, {.apply = true})) {
    added += static_cast<int64_t>(one.result->added) -
             static_cast<int64_t>(one.result->saved);
  }
  Free();
  EXPECT_EQ(static_cast<int64_t>(Size()), static_cast<int64_t>(before) + added);
  EXPECT_EQ(FunctionThatMakes(whole), "deep-twice");
  EXPECT_EQ(FunctionThatMakes(part), "join");
  EXPECT_EQ(Read(part), kPart);
}

// It leaves as a part of another object, and is back once nobody needs that.
TEST_F(UpgradeTest, APartThatLeavesTheDeepArchiveMayComeBack) {
  ObjectId part = Ask(Twice("a"));
  ASSERT_THAT(store_->SetMode(part, Mode::kDeep), IsOk());
  RunAll({DeepHalves()}, {.apply = true});
  Free();
  ASSERT_THAT(FindUntried(*store_, {DeepHalves()}), IsOkAndHolds(IsEmpty()));
  const std::string kWhole = Twice("a") + Twice("a");
  ObjectId whole = Ask(kWhole);
  Candidate nested = Halves(1);
  nested.plan =
      [](const Bytes &bytes,
         Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId half, made.Keep(Text(scratch, Half("a"))));
    ASSIGN_OR_RETURN(ObjectId twice,
                     made.Make({.function = scratch.Keep(JoinFunction()),
                                .parameters = "",
                                .inputs = {half, half}},
                               Text(scratch, Twice("a"))));
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = {twice, twice}},
                              bytes)
                        .status());
    return made;
  };
  RunAll({OnlyOf(kWhole, nested), DeepHalves()}, {.apply = true});
  ASSERT_EQ(FunctionThatMakes(part), "join");
  ASSERT_THAT(store_->RemoveRoot(whole), IsOk());
  Free();
  ASSERT_OK_AND_ASSIGN(std::vector<Untried> untried,
                       FindUntried(*store_, {DeepHalves()}));
  EXPECT_TRUE(absl::c_any_of(
      untried, [&](const Untried &one) { return one.id == part; }));
}

// The bytes of a part stay beside a recipe that needs a file outside.
TEST_F(UpgradeTest, CountsTheBytesOfAPartThatNeedsAFile) {
  std::string file = root_ + "/half";
  ASSERT_THAT(bedrock::WriteStringToFile(file, Half("a")), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId half, store_->Locate(file));
  ASSERT_OK_AND_ASSIGN(ObjectId part, IdOf(*InMemory(Twice("a"))));
  Conversion conversion = {
      .recipe = {.object = part,
                 .size = Twice("a").size(),
                 .function = std::string(JoinFunction()->name()),
                 .version = JoinFunction()->version(),
                 .parameters = "",
                 .inputs = {half, half}},
      .original = nullptr};
  ASSERT_THAT(store_->Commit(std::span(&conversion, 1)), IsOk());
  ASSERT_THAT(store_->AddRoot(part), IsOk());
  const std::string kWhole = Twice("a") + Twice("a");
  ObjectId whole = Ask(kWhole);
  uint64_t before = Size();
  std::vector<Report> reports =
      RunAll({OnlyOf(kWhole, Halves(1))}, {.apply = true});
  uint64_t saved = 0;
  for (const Report &one : reports) saved += one.result->saved;
  EXPECT_GT(saved, 1500);
  EXPECT_EQ(FunctionThatMakes(whole), "join");
  Free();
  EXPECT_EQ(Size(), before - saved);
  EXPECT_THAT(store_->IsStored(part), IsOkAndHolds(true));
}

// No change of the disk that fails on the way out loses the object, or keeps it
// from getting back in.
TEST_F(UpgradeTest, LeavesTheDeepArchiveWhereverItIsStopped) {
  const std::vector<Candidate> kCandidates = {DeepHalves()};
  int failed = 0;
  for (size_t i = 0;; ++i) {
    std::string name = absl::StrCat("a", i, "-");
    ObjectId id = Ask(Twice(name));
    ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
    RunAll(kCandidates, {.apply = true});
    Free();
    ASSERT_THAT(store_->SetMode(id, Mode::kNormal), IsOk());
    bool was_stopped = false;
    {
      DiskRecorder recorder(root_ + "/store", i, ENOSPC);
      EXPECT_THAT(
          Upgrade(*store_, kCandidates, {.scratch = root_, .apply = true},
                  [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                    was_stopped = !one.ok() || !one->noted.ok();
                    return absl::OkStatus();
                  }),
          IsOk());
    }
    Open();
    EXPECT_EQ(Read(id), Twice(name));
    Free();
    EXPECT_EQ(Read(id), Twice(name));
    RunAll(kCandidates, {.apply = true});
    Free();
    EXPECT_EQ(FunctionThatMakes(id), "none");
    EXPECT_EQ(Read(id), Twice(name));
    ASSERT_THAT(store_->SetMode(id, Mode::kDeep), IsOk());
    RunAll(kCandidates, {.apply = true});
    EXPECT_EQ(FunctionThatMakes(id), "deep-twice");
    ASSERT_THAT(store_->RemoveRoot(id), IsOk());
    Free();
    if (!was_stopped) break;
    ++failed;
  }
  EXPECT_GT(failed, 5);
}

// A part that a normal root needs too stays as it is, and the numbers say so.
TEST_F(UpgradeTest, CountsWhatADeepFormMayNotReplace) {
  ObjectId part = Ask(Twice("a"));
  ObjectId whole = Ask(Twice("a") + Twice("a"));
  Candidate nested = DeepHalves();
  nested.name = "nested";
  nested.plan =
      [](const Bytes &bytes,
         Scratch &scratch) -> absl::StatusOr<std::optional<ObjectPlan>> {
    ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
    if (text != Twice("a") + Twice("a")) return std::nullopt;
    ObjectPlan made(scratch);
    ASSIGN_OR_RETURN(ObjectId half, made.Keep(Text(scratch, Half("a"))));
    ASSIGN_OR_RETURN(
        ObjectId twice,
        made.Make({.function = scratch.Keep(std::make_unique<DeepTwice>()),
                   .parameters = "",
                   .inputs = {half}},
                  Text(scratch, Twice("a"))));
    RETURN_IF_ERROR(made.Make({.function = scratch.Keep(JoinFunction()),
                               .parameters = "",
                               .inputs = {twice, twice}},
                              bytes)
                        .status());
    return made;
  };
  ASSERT_THAT(store_->SetMode(whole, Mode::kDeep), IsOk());
  uint64_t before = Size();
  std::vector<Report> tried = RunAll({nested}, {});
  std::vector<Report> taken = RunAll({nested}, {.apply = true});
  uint64_t saved = 0;
  for (const Report &one : taken) saved += one.result->saved;
  for (const Report &one : tried) saved -= one.result->saved;
  EXPECT_EQ(saved, 0);
  for (const Report &one : taken) saved += one.result->saved;
  EXPECT_GT(saved, 1500);
  EXPECT_EQ(FunctionThatMakes(part), "none");
  EXPECT_EQ(FunctionThatMakes(whole), "join");
  EXPECT_THAT(store_->IsDeep(part), IsOkAndHolds(false));
  Free();
  EXPECT_EQ(Size(), before - saved);
  EXPECT_EQ(Read(whole), Twice("a") + Twice("a"));
}

// As a file that lies in an archive, which the archive is then to be made from.
TEST_F(UpgradeTest, MakesAnObjectFromWhatWasMadeFromIt) {
  std::string text = Twice("a");
  ObjectId id = Ask(text);
  std::string half = Half("a");
  ObjectId half_id = AskForHalfOf(id, half);
  uint64_t before = Size();

  // A wrong plan costs the half no recipe.
  for (const Report &one : Run(Halves(1, /*is_wrong=*/true))) {
    if (one.id == id) EXPECT_FALSE(one.result.ok());
  }
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                       store_->FindRecipe(half_id));
  EXPECT_TRUE(recipe.has_value());

  for (bool apply : {false, true}) {
    uint64_t saved = 0;
    for (const Report &one : Run(Halves(1), apply)) {
      ASSERT_THAT(one.result, IsOk());
      saved += one.result->saved;
    }
    EXPECT_GT(saved, 1500);
    if (!apply) continue;
    Free();
    EXPECT_EQ(Size(), before - saved);
  }
  EXPECT_EQ(Read(id), text);
  EXPECT_EQ(Read(half_id), half);
  EXPECT_THAT(FindUntried(*store_, {Halves(1)}), IsOkAndHolds(IsEmpty()));
}

TEST_F(UpgradeTest, TakesTheSmallestOfSeveralForms) {
  Candidate longer = {
      .name = "longer",
      .number = 1,
      .plan = [](const Bytes &bytes, Scratch &scratch)
          -> absl::StatusOr<std::optional<ObjectPlan>> {
        ASSIGN_OR_RETURN(std::string text, ReadAll(bytes));
        ObjectPlan made(scratch);
        ASSIGN_OR_RETURN(ObjectId id,
                         made.Keep(Text(scratch, absl::StrCat(text, text))));
        RETURN_IF_ERROR(
            made.Make({.function = scratch.Keep(SliceFunction()),
                       .parameters = SliceParameters(0, text.size()),
                       .inputs = {id}},
                      bytes)
                .status());
        return made;
      }};
  ObjectId id = Ask(Twice("a"));
  uint64_t before = Size();
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, {longer, Halves(1), longer},
              {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                EXPECT_THAT(one, IsOk());
                if (one.ok() && one->saved != 0) {
                  saved += one->saved;
                  EXPECT_EQ(one->candidate, "halves");
                }
                return absl::OkStatus();
              }),
      IsOk());
  Free();
  EXPECT_EQ(Size(), before - saved);
  EXPECT_GT(saved, 1500);
  EXPECT_EQ(Read(id), Twice("a"));
}

TEST_F(UpgradeTest, AWrongFormIsNotTakenAndNotKeptFromTheNextRun) {
  std::string text = Twice("a");
  ObjectId id = Ask(text);
  for (bool apply : {false, true, true}) {
    std::vector<Report> reports = Run(Halves(1, /*is_wrong=*/true), apply);
    ASSERT_THAT(reports, SizeIs(1));
    EXPECT_THAT(reports[0].result, StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(store_->FindRecipe(id), IsOkAndHolds(std::nullopt));
    EXPECT_EQ(Read(id), text);
  }
  std::vector<Report> reports = Run(Halves(1));
  ASSERT_THAT(reports, SizeIs(1));
  EXPECT_THAT(reports[0].result, IsOk());
}

TEST_F(UpgradeTest, GoesOnWhereItWasStopped) {
  std::vector<ObjectId> ids = {Ask(Twice("a")), Ask(Twice("b"))};
  std::vector<ObjectId> done;
  for (int i = 0; i < 3; ++i) {
    absl::Status status =
        Upgrade(*store_, {Halves(1)}, {.scratch = root_, .apply = true},
                [&](const ObjectId &id, const absl::StatusOr<Upgraded> &one) {
                  EXPECT_THAT(one, IsOk());
                  done.push_back(id);
                  return absl::CancelledError();
                });
    EXPECT_EQ(status.ok(), i == 2);
  }
  EXPECT_THAT(done, testing::UnorderedElementsAreArray(ids));
}

TEST_F(UpgradeTest, UndoPutsBackWhatWasThere) {
  ObjectId id = Ask(Twice("a"));
  uint64_t before = Size();
  Run(Halves(1));
  ASSERT_THAT(store_->Undo(id), IsOk());
  Free();
  EXPECT_EQ(Size(), before);
  EXPECT_EQ(Read(id), Twice("a"));
  // It is not taken again right away.
  EXPECT_THAT(Run(Halves(1)), IsEmpty());
}

// With what this refold has.
TEST_F(UpgradeTest, AShortFileMayUnpackToAWholeDisc) {
  Ask(Twice("a"));
  bool may_unpack = false;
  Candidate disc = {.name = "disc", .number = 1, .plan = nullptr};
  disc.plan = [&](const Bytes &, Scratch &scratch) {
    may_unpack = scratch.TakeUnpacked(1'459'978'240);
    return std::nullopt;
  };
  Run(disc);
  EXPECT_TRUE(may_unpack);
}

TEST_F(UpgradeTest, PacksWhatIsStoredWhole) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i * i, "\n");
  ObjectId id = Ask(text);
  std::vector<Report> reports;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &one, const absl::StatusOr<Upgraded> &result) {
                reports.push_back({one, result});
                return absl::OkStatus();
              }),
      IsOk());
  ASSERT_THAT(reports, SizeIs(1));
  ASSERT_THAT(reports[0].result, IsOk());
  EXPECT_GT(reports[0].result->saved, text.size() / 2);
  Free();
  EXPECT_EQ(Read(id), text);
  EXPECT_LT(Size(), text.size() / 2);
}

// No proof: it is about which plan is taken.
TEST_F(UpgradeTest, TakesNoFormThatWouldTakeTooLongToRead) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i * i, "\n");
  Ask(text);
  auto saved = [&](const ReadLimits &limits) {
    std::vector<uint64_t> each;
    for (const Report &one :
         RunAll(AllCandidates(), {.apply = false, .limits = limits})) {
      if (one.result.ok()) each.push_back(one.result->saved);
    }
    return each;
  };
  EXPECT_THAT(saved({.seconds = 1e-6}), ElementsAre(0));
  EXPECT_THAT(saved({}), ElementsAre(Gt(0)));
}

// No proof, as the one above.
TEST_F(UpgradeTest, TriesAgainWhatOtherLimitsHeldBack) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i * i, "\n");
  ObjectId id = Ask(text);
  auto untried = [&](const ReadLimits &limits) {
    return ValueOrFailure(
               FindUntried(*store_, AllCandidates(), {.limits = limits}))
        .size();
  };
  const ReadLimits kStrict = {.seconds = 1e-6};
  RunAll(AllCandidates(), {.apply = true, .limits = kStrict});
  EXPECT_EQ(untried(kStrict), 0);
  EXPECT_EQ(untried({}), 1);
  std::vector<Report> reports = RunAll(AllCandidates(), {.apply = true});
  ASSERT_THAT(reports, SizeIs(1));
  ASSERT_THAT(reports[0].result, IsOk());
  EXPECT_GT(reports[0].result->saved, text.size() / 2);
  // Nothing held that one back.
  EXPECT_EQ(untried({.seconds = 9}), 0);
  EXPECT_EQ(Read(id), text);
}

// Stopped at any step, by a kill, a power cut or a full disk, the store still
// has the object, and the next run ends what this one began.
void UpgradeTest::StopEverywhere(
    const ObjectId &id, const std::map<ObjectId, std::string> &asked_for) {
  std::string path = root_ + "/store";
  auto read_files = [&] {
    Files files;
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(path)) {
      std::string name = std::filesystem::relative(entry.path(), path).string();
      if (!entry.is_regular_file() || name.starts_with("new")) continue;
      absl::StatusOr<std::string> bytes =
          bedrock::ReadFileToString(entry.path().string());
      EXPECT_THAT(bytes, IsOk());
      files[name] = *bytes;
    }
    return files;
  };
  auto write_files = [&](const Files &files) {
    store_.reset();
    bedrock::RemoveAll(path);
    for (const auto &[name, bytes] : files) {
      std::filesystem::path file = path + "/" + name;
      std::filesystem::create_directories(file.parent_path());
      ASSERT_THAT(bedrock::WriteStringToFile(file.string(), bytes), IsOk());
    }
    Open();
  };
  const Files kBefore = read_files();
  std::vector<DiskChange> changes;
  {
    DiskRecorder recorder(path);
    EXPECT_THAT(Run(Halves(1)),
                SizeIs(asked_for.contains(id) ? asked_for.size() : 2));
    changes = recorder.changes();
  }
  ASSERT_GT(changes.size(), 10);

  auto check = [&](const Files &files) {
    auto expect_all = [&] {
      for (const auto &[one, text] : asked_for) EXPECT_EQ(Read(one), text);
    };
    // Without an upgrade after it, and with one.
    write_files(files);
    expect_all();
    Free();
    expect_all();
    write_files(files);
    for (const Report &one : Run(Halves(1))) EXPECT_THAT(one.result, IsOk());
    Free();
    expect_all();
    // It ends as if it had not been stopped.
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe, store_->FindRecipe(id));
    EXPECT_EQ(recipe.has_value(), asked_for.contains(id));
    EXPECT_THAT(store_->List(),
                IsOkAndHolds(SizeIs(asked_for.contains(id) ? 2 : 1)));
  };
  std::set<Files> seen;
  for (size_t count = 0; count <= changes.size(); ++count) {
    ForEachCrash(kBefore, changes, count, [&](const Files &files) {
      if (seen.insert(files).second) check(files);
    });
  }
  EXPECT_GT(seen.size(), 5);
  int not_noted = 0;
  for (size_t i = 0; i < changes.size(); ++i) {
    write_files(kBefore);
    std::vector<Report> reports;
    {
      DiskRecorder recorder(path, i, ENOSPC);
      reports = Run(Halves(1));
    }
    bool is_told = false;
    for (const Report &one : reports) {
      if (!one.result.ok() || !one.result->noted.ok()) is_told = true;
      if (one.id != id || !one.result.ok()) continue;
      EXPECT_GT(one.result->saved, 1500);
      ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                           store_->FindRecipe(id));
      EXPECT_TRUE(recipe.has_value());
      // Only a note of what was tried is missing.
      if (!one.result->noted.ok()) ++not_noted;
    }
    EXPECT_TRUE(is_told);
    check(read_files());
  }
  EXPECT_GT(not_noted, 0);
}

TEST_F(UpgradeTest, LosesNothingWhereverItIsStopped) {
  ObjectId id = Ask(Twice("a"));
  StopEverywhere(id, {{id, Twice("a")}});
}

// The half loses its recipe on the way.
TEST_F(UpgradeTest, LosesNothingWhereACircleIsOpened) {
  ObjectId id = Ask(Twice("a"));
  ObjectId half = AskForHalfOf(id, Half("a"));
  StopEverywhere(id, {{id, Twice("a")}, {half, Half("a")}});
}

// What it was made from is needless in the end.
TEST_F(UpgradeTest, LosesNothingWhereOnlyAPartWasAskedFor) {
  ObjectId id = Ask(Twice("a"));
  ObjectId half = AskForHalfOf(id, Half("a"));
  ASSERT_THAT(store_->RemoveRoot(id), IsOk());
  StopEverywhere(id, {{half, Half("a")}});
}

}  // namespace
}  // namespace refold
