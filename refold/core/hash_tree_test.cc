// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/hash_tree.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/hash.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

// No two of its parts are the same.
std::string Content(size_t size) {
  std::string content(size, '\0');
  uint32_t state = 1;
  for (char &c : content) {
    state = state * 1664525 + 1013904223;
    c = static_cast<char>(state >> 24);
  }
  return content;
}

TreeHasher::Tree TreeOf(std::string_view content, size_t block) {
  TreeHasher hasher;
  for (; !content.empty();
       content.remove_prefix(std::min(block, content.size()))) {
    hasher.Update(bedrock::BlobOf(content.substr(0, block)));
  }
  return hasher.Finish();
}

std::span<const uint8_t> PartOf(std::string_view content, uint64_t part) {
  return bedrock::BlobOf(content.substr(part * kPartBytes, kPartBytes));
}

// Around each number of parts whose tree has another shape.
std::vector<size_t> Sizes() {
  std::vector<size_t> sizes = {0, 1, 1023, 1024, 1025, kPartBytes / 2 + 1};
  for (size_t parts = 1; parts <= 17; ++parts) {
    for (size_t size :
         {parts * kPartBytes - 1, parts * kPartBytes, parts * kPartBytes + 1,
          parts * kPartBytes + 1024, parts * kPartBytes + 5000}) {
      sizes.push_back(size);
    }
  }
  return sizes;
}

TEST(HashTreeTest, HasTheIdThatBlake3Gives) {
  for (size_t size : Sizes()) {
    std::string content = Content(size);
    Blake3 hash;
    hash.Update(bedrock::BlobOf(content));
    for (size_t block : {size_t{1000}, kPartBytes, 3 * kPartBytes + 7}) {
      TreeHasher::Tree tree = TreeOf(content, block);
      EXPECT_EQ(tree.id.hash, hash.Digest()) << size << " " << block;
      EXPECT_EQ(tree.kept.size(), TreeBytes(size)) << size << " " << block;
      EXPECT_EQ(tree.kept.empty(), !HasTree(size)) << size << " " << block;
    }
  }
}

TEST(HashTreeTest, ProvesEachPartAndNoOther) {
  for (size_t size : Sizes()) {
    std::string content = Content(size);
    TreeHasher::Tree tree = TreeOf(content, kPartBytes);
    ASSERT_OK_AND_ASSIGN(
        PartChecker checker,
        PartChecker::Create(tree.id, size, InMemory(tree.kept)));
    for (uint64_t part = 0; part < PartsOf(size); ++part) {
      EXPECT_THAT(checker.Check(part, PartOf(content, part)), IsOk())
          << size << " " << part;
      EXPECT_THAT(checker.Check(part + 1, PartOf(content, part)),
                  StatusIs(absl::StatusCode::kDataLoss));
      std::string other(content.substr(part * kPartBytes, kPartBytes));
      EXPECT_THAT(checker.Check(part, bedrock::BlobOf(other + "x")),
                  StatusIs(absl::StatusCode::kDataLoss));
      if (other.empty()) continue;
      other.back() ^= 1;
      EXPECT_THAT(checker.Check(part, bedrock::BlobOf(other)),
                  StatusIs(absl::StatusCode::kDataLoss));
      other.pop_back();
      EXPECT_THAT(checker.Check(part, bedrock::BlobOf(other)),
                  StatusIs(absl::StatusCode::kDataLoss));
    }
  }
}

// Whichever hash is damaged, no other bytes pass, and the parts that do not
// need it still do.
TEST(HashTreeTest, TakesNothingFromADamagedTreeOnTrust) {
  constexpr size_t kSize = 6 * kPartBytes + 1;
  std::string content = Content(kSize);
  TreeHasher::Tree tree = TreeOf(content, kPartBytes);
  constexpr size_t kHeader = 56;
  int needed = 0;
  for (size_t at = kHeader; at < tree.kept.size(); at += 32) {
    std::string kept = tree.kept;
    kept[at] ^= 1;
    ASSERT_OK_AND_ASSIGN(PartChecker checker,
                         PartChecker::Create(tree.id, kSize, InMemory(kept)));
    bool is_needed = false;
    for (uint64_t part = 0; part < PartsOf(kSize); ++part) {
      absl::Status status = checker.Check(part, PartOf(content, part));
      if (status.ok()) continue;
      is_needed = true;
      EXPECT_THAT(status, StatusIs(absl::StatusCode::kFailedPrecondition));
    }
    if (is_needed) ++needed;
  }
  // Of 7, 4 and 2 nodes. The last part is left over once, and only the higher
  // of its two hashes is read.
  EXPECT_EQ(needed, 12);
  // The hash of other bytes in place of the right one.
  std::string other = Content(kSize);
  other[0] ^= 1;
  ASSERT_OK_AND_ASSIGN(
      PartChecker checker,
      PartChecker::Create(
          tree.id, kSize,
          InMemory(tree.kept.substr(0, kHeader) +
                   TreeOf(other, kPartBytes).kept.substr(kHeader))));
  EXPECT_THAT(checker.Check(0, PartOf(other, 0)),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(HashTreeTest, RefusesTheTreeOfAnotherObjectOrSize) {
  constexpr size_t kSize = 2 * kPartBytes;
  TreeHasher::Tree tree = TreeOf(Content(kSize), kPartBytes);
  auto create = [&](const ObjectId &id, uint64_t size, std::string_view kept) {
    return PartChecker::Create(id, size, InMemory(kept)).status();
  };
  EXPECT_THAT(create(tree.id, kSize, tree.kept), IsOk());
  EXPECT_THAT(create(tree.id, kSize - 1, tree.kept),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(create({}, kSize, tree.kept),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(create(tree.id, kSize, tree.kept + "x"),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(create(tree.id, kSize, ""),
              StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
