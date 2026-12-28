// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packed_objects.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;

ObjectId IdWith(uint8_t first) {
  ObjectId id{};
  id.hash[0] = first;
  return id;
}

absl::StatusOr<std::unique_ptr<const Bytes>> FindNothing(std::string_view,
                                                         const ObjectId &) {
  return nullptr;
}

std::string TextOf(const Bytes *absl_nullable bytes) {
  if (bytes == nullptr) return "nothing";
  absl::StatusOr<std::string> text = ReadAll(*bytes);
  if (!text.ok()) return text.status().ToString();
  return *text;
}

TEST(PackedObjectsTest, KnowsOnlyWhatTheFileBeforeUsed) {
  PackedObjects objects;
  ASSERT_THAT(objects.BeginFile(testing::TempDir(), FindNothing), IsOk());
  EXPECT_EQ(objects.Find("a", IdWith(1)), nullptr);
  std::unique_ptr<const Bytes> one = InMemory("one");
  std::unique_ptr<const Bytes> two = InMemory("two");
  objects.Note("a", IdWith(1), 100, *one);
  objects.Note("a", IdWith(2), 20, *two);
  EXPECT_EQ(objects.packed_bytes(), 120U);
  EXPECT_EQ(objects.Find("a", IdWith(1)), one.get());

  ASSERT_THAT(objects.BeginFile(testing::TempDir(), FindNothing), IsOk());
  EXPECT_EQ(objects.packed_bytes(), 0U);
  // In the file of this one: that of the one before goes with the next.
  const Bytes *copy = objects.Find("a", IdWith(1));
  EXPECT_NE(copy, one.get());
  EXPECT_EQ(TextOf(copy), "one");
  EXPECT_EQ(objects.Find("a", IdWith(1)), copy);

  ASSERT_THAT(objects.BeginFile(testing::TempDir(), FindNothing), IsOk());
  EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "one");
  EXPECT_EQ(objects.Find("a", IdWith(2)), nullptr);
}

TEST(PackedObjectsTest, FindsWhatTheStoreHas) {
  PackedObjects objects;
  ASSERT_THAT(
      objects.BeginFile(testing::TempDir(),
                        [&](std::string_view function, const ObjectId &id)
                            -> absl::StatusOr<std::unique_ptr<const Bytes>> {
                          if (function != "a") return nullptr;
                          if (id == IdWith(1)) return InMemory("stored");
                          if (id == IdWith(2))
                            return absl::DataLossError("damaged");
                          if (id == IdWith(3))
                            return std::make_unique<MemoryBytes>("bad", 1);
                          return nullptr;
                        }),
      IsOk());
  EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "stored");
  EXPECT_EQ(objects.Find("a", IdWith(2)), nullptr);
  EXPECT_EQ(objects.Find("a", IdWith(3)), nullptr);
  EXPECT_EQ(objects.Find("a", IdWith(4)), nullptr);
  EXPECT_EQ(objects.Find("b", IdWith(1)), nullptr);
}

TEST(PackedObjectsTest, WhatEachFunctionTakesIsApart) {
  PackedObjects objects;
  ASSERT_THAT(objects.BeginFile(testing::TempDir(), FindNothing), IsOk());
  std::unique_ptr<const Bytes> for_a = InMemory("for a");
  objects.Note("a", IdWith(1), 100, *for_a);
  EXPECT_EQ(objects.Find("b", IdWith(1)), nullptr);
  std::unique_ptr<const Bytes> for_b = InMemory("for b");
  objects.Note("b", IdWith(1), 100, *for_b);
  EXPECT_EQ(objects.packed_bytes(), 200U);
  for (int file = 0; file < 2; ++file) {
    EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "for a");
    EXPECT_EQ(TextOf(objects.Find("b", IdWith(1))), "for b");
    ASSERT_THAT(objects.BeginFile(testing::TempDir(), FindNothing), IsOk());
  }
}

}  // namespace
}  // namespace refold
