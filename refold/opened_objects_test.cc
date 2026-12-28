// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof of these: they are about when a destructor runs, and what other
// threads do meanwhile, and crux-llvm knows neither threads nor absl::Mutex.
#include "refold/opened_objects.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::NotNull;

ObjectId IdOf(uint8_t number) {
  ObjectId id;
  id.hash[0] = number;
  return id;
}

// Its name, and its input behind that. It says when it goes, and reads its
// input once more then.
class Named : public Bytes {
 public:
  Named(std::string_view name, std::vector<std::string> &gone,
        const Bytes *input = nullptr)
      : name_(name), gone_(gone), input_(input) {}
  ~Named() override { gone_.push_back(Text()); }

  uint64_t size() const override { return Text().size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return InMemory(Text())->ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(
      uint64_t offset, size_t /*most*/) const override {
    return std::vector<uint64_t>{offset, size()};
  }

 private:
  std::string Text() const {
    if (input_ == nullptr) return name_;
    absl::StatusOr<std::string> text = ReadAll(*input_);
    if (!text.ok()) return absl::StrCat(name_, text.status().ToString());
    return absl::StrCat(name_, *text);
  }

  std::string name_;
  std::vector<std::string> &gone_;
  const Bytes *input_;
};

TEST(OpenedObjectsTest, GoBeforeWhatTheyRead) {
  std::vector<std::string> gone;
  OpenedObjects inputs;
  const Bytes &first = inputs.Add(std::make_unique<Named>("a", gone));
  const Bytes &second = inputs.Add(std::make_unique<Named>("b", gone, &first));
  inputs.Add(std::make_unique<Named>("c", gone, &second));
  std::unique_ptr<const Bytes> object = OpenedObjects::Last(std::move(inputs));
  EXPECT_THAT(ReadAll(*object), IsOkAndHolds("cba"));
  EXPECT_THAT(object->PartsFrom(1, 1), IsOkAndHolds(ElementsAre(1, 3)));
  EXPECT_THAT(gone, IsEmpty());
  object = nullptr;
  EXPECT_THAT(gone, ElementsAre("cba", "ba", "a"));
}

TEST(KeptObjectsTest, TheOneThatWasUsedLeastLatelyGoes) {
  std::vector<std::string> gone;
  KeptObjects kept(2);
  kept.Keep(IdOf(1), true, true, std::make_unique<Named>("a", gone));
  kept.Keep(IdOf(2), true, true, std::make_unique<Named>("b", gone));
  EXPECT_THAT(kept.Find(IdOf(1), true), NotNull());
  EXPECT_THAT(kept.Find(IdOf(1), false), IsNull());
  EXPECT_THAT(kept.Find(IdOf(3), true), IsNull());
  kept.Keep(IdOf(1), false, true, std::make_unique<Named>("c", gone));
  EXPECT_THAT(gone, ElementsAre("b"));
  // In the place of the one of the same name.
  kept.Keep(IdOf(1), true, true, std::make_unique<Named>("d", gone));
  EXPECT_THAT(gone, ElementsAre("b", "a"));
  EXPECT_THAT(ReadAll(*kept.Find(IdOf(1), true)), IsOkAndHolds("d"));
  EXPECT_THAT(ReadAll(*kept.Find(IdOf(1), false)), IsOkAndHolds("c"));
}

TEST(KeptObjectsTest, WhatIsLentStays) {
  std::vector<std::string> gone;
  KeptObjects kept(1);
  std::unique_ptr<const Bytes> first =
      kept.Keep(IdOf(1), true, true, std::make_unique<Named>("a", gone));
  std::unique_ptr<const Bytes> second =
      kept.Keep(IdOf(2), true, true, std::make_unique<Named>("b", gone));
  // Both can be lent once more.
  std::unique_ptr<const Bytes> again = kept.Find(IdOf(1), true);
  ASSERT_THAT(again, NotNull());
  EXPECT_THAT(again->PartsFrom(0, 1), IsOkAndHolds(ElementsAre(0, 1)));
  first = nullptr;
  // What is lent takes no room from the others.
  second = nullptr;
  EXPECT_THAT(gone, IsEmpty());
  again = nullptr;
  EXPECT_THAT(gone, ElementsAre("b"));

  // It is there, but not found again.
  again = kept.Find(IdOf(1), true);
  ASSERT_THAT(again, NotNull());
  kept.Clear();
  EXPECT_THAT(kept.Find(IdOf(1), true), IsNull());
  EXPECT_THAT(ReadAll(*again), IsOkAndHolds("a"));
  EXPECT_THAT(gone, ElementsAre("b"));
  again = nullptr;
  EXPECT_THAT(gone, ElementsAre("b", "a"));
}

TEST(KeptObjectsTest, OneThatDoesNotStayGoesWithItsLastBorrower) {
  std::vector<std::string> gone;
  KeptObjects kept(4);
  std::unique_ptr<const Bytes> first =
      kept.Keep(IdOf(1), true, false, std::make_unique<Named>("a", gone));
  std::unique_ptr<const Bytes> second = kept.Find(IdOf(1), true);
  ASSERT_THAT(second, NotNull());
  first = nullptr;
  EXPECT_THAT(gone, IsEmpty());
  second = nullptr;
  EXPECT_THAT(gone, ElementsAre("a"));
  EXPECT_THAT(kept.Find(IdOf(1), true), IsNull());
}

TEST(KeptObjectsTest, OneMayHaveAnotherLentToIt) {
  std::vector<std::string> gone;
  {
    KeptObjects kept(4);
    auto keep = [&](uint8_t number, std::string_view name,
                    std::unique_ptr<const Bytes> input) {
      OpenedObjects inputs;
      const Bytes &lent = inputs.Add(std::move(input));
      return kept.Keep(
          IdOf(number), true, true,
          OpenedObjects::Join(std::make_unique<Named>(name, gone, &lent),
                              std::move(inputs)));
    };
    keep(3, "c", keep(2, "b", keep(1, "a", InMemory("."))));
    kept.Clear();
    EXPECT_THAT(gone, ElementsAre("cba.", "ba.", "a."));
    gone.clear();
    keep(3, "c", keep(2, "b", keep(1, "a", InMemory("."))));
    EXPECT_THAT(gone, IsEmpty());
  }
  EXPECT_THAT(gone, ElementsAre("cba.", "ba.", "a."));
}

TEST(KeptObjectsTest, ManyMayUseItAtOnce) {
  KeptObjects kept(2);
  std::vector<std::jthread> threads;
  for (uint32_t seed = 0; seed < 6; ++seed) {
    threads.emplace_back([&, seed] {
      std::mt19937 random(seed);
      for (int i = 0; i < 5'000; ++i) {
        auto number = static_cast<uint8_t>(random() % 5);
        std::unique_ptr<const Bytes> bytes = kept.Find(IdOf(number), true);
        if (bytes == nullptr) {
          bytes = kept.Keep(IdOf(number), true, true,
                            InMemory(std::to_string(number)));
        }
        if (random() % 50 == 0) kept.Clear();
        ASSERT_THAT(ReadAll(*bytes), IsOkAndHolds(std::to_string(number)));
      }
    });
  }
}

}  // namespace
}  // namespace refold
