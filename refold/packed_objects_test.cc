// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packed_objects.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

ObjectId IdWith(uint8_t first) {
  ObjectId id{};
  id.hash[0] = first;
  return id;
}

absl::StatusOr<std::shared_ptr<const Bytes>> FindNothing(std::string_view,
                                                         const ObjectId &) {
  return nullptr;
}

absl::StatusOr<std::shared_ptr<const Bytes>> CopyOf(const Bytes &bytes) {
  absl::StatusOr<std::string> text = ReadAll(bytes);
  if (!text.ok()) return text.status();
  return InMemory(*text);
}

std::string TextOf(const std::shared_ptr<const Bytes> &bytes) {
  return bytes == nullptr ? "nothing" : ReadAll(*bytes).value_or("an error");
}

TEST(PackedObjectsTest, KnowsOnlyWhatTheFileBeforeUsed) {
  PackedObjects objects;
  objects.BeginFile(FindNothing, CopyOf);
  EXPECT_EQ(objects.Find("a", IdWith(1)), nullptr);
  std::shared_ptr<const Bytes> one = InMemory("one");
  std::shared_ptr<const Bytes> two = InMemory("two");
  objects.Note("a", IdWith(1), 100, one);
  objects.Note("a", IdWith(2), 20, two);
  EXPECT_EQ(objects.packed_bytes(), 120U);
  EXPECT_EQ(objects.Find("a", IdWith(1)), one);

  objects.BeginFile(FindNothing, CopyOf);
  EXPECT_EQ(objects.packed_bytes(), 0U);
  // The bytes themselves would keep all that was made for that file.
  std::shared_ptr<const Bytes> copy = objects.Find("a", IdWith(1));
  EXPECT_NE(copy, one);
  EXPECT_EQ(TextOf(copy), "one");
  EXPECT_EQ(objects.Find("a", IdWith(1)), copy);

  objects.BeginFile(FindNothing, CopyOf);
  EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "one");
  EXPECT_EQ(objects.Find("a", IdWith(2)), nullptr);
}

TEST(PackedObjectsTest, FindsWhatTheStoreHas) {
  PackedObjects objects;
  objects.BeginFile(
      [&](std::string_view function,
          const ObjectId &id) -> absl::StatusOr<std::shared_ptr<const Bytes>> {
        if (function != "a") return nullptr;
        if (id == IdWith(1)) return InMemory("stored");
        if (id == IdWith(2)) return absl::DataLossError("damaged");
        if (id == IdWith(3)) return std::make_shared<MemoryBytes>("bad", 1);
        return nullptr;
      },
      CopyOf);
  EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "stored");
  EXPECT_EQ(objects.Find("a", IdWith(2)), nullptr);
  EXPECT_EQ(objects.Find("a", IdWith(3)), nullptr);
  EXPECT_EQ(objects.Find("a", IdWith(4)), nullptr);
  EXPECT_EQ(objects.Find("b", IdWith(1)), nullptr);
}

TEST(PackedObjectsTest, WhatEachFunctionTakesIsApart) {
  PackedObjects objects;
  objects.BeginFile(FindNothing, CopyOf);
  objects.Note("a", IdWith(1), 100, InMemory("for a"));
  EXPECT_EQ(objects.Find("b", IdWith(1)), nullptr);
  objects.Note("b", IdWith(1), 100, InMemory("for b"));
  EXPECT_EQ(objects.packed_bytes(), 200U);
  for (int file = 0; file < 2; ++file) {
    EXPECT_EQ(TextOf(objects.Find("a", IdWith(1))), "for a");
    EXPECT_EQ(TextOf(objects.Find("b", IdWith(1))), "for b");
    objects.BeginFile(FindNothing, CopyOf);
  }
}

}  // namespace
}  // namespace refold
