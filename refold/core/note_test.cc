// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/note.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/hash.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

ObjectId AnId(uint8_t first) {
  ObjectId id;
  id.hash.front() = first;
  return id;
}
Root ARoot() { return {.object = AnId(1), .is_manifest = true}; }
Root ADeepRoot() {
  return {.object = AnId(1), .is_manifest = true, .mode = Mode::kDeep};
}
Former AFormer() {
  return {.object = AnId(1),
          .has_bytes = true,
          .recipe = Recipe{.object = AnId(1),
                           .size = 3,
                           .function = "f",
                           .version = 2,
                           .parameters = std::string("\0p", 2),
                           .inputs = {AnId(2), AnId(3)},
                           .input_sizes = {4, 5},
                           .proved_by = "me"}};
}
Tried ATried() {
  return {.object = AnId(1), .candidates = {{"one", 1}, {"two", 300}}};
}
std::string HashOf(std::string_view text) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(text));
  return ObjectId{.hash = hash.Digest()}.Hex();
}

TEST(NoteTest, ComesBackFromItsBytes) {
  EXPECT_THAT(DecodeRoot(EncodeRoot(ARoot())), IsOkAndHolds(ARoot()));
  EXPECT_THAT(DecodeRoot(EncodeRoot(Root())), IsOkAndHolds(Root()));
  EXPECT_THAT(DecodeRoot(EncodeRoot(ADeepRoot())), IsOkAndHolds(ADeepRoot()));
  EXPECT_THAT(DecodeFormer(EncodeFormer(AFormer())), IsOkAndHolds(AFormer()));
  EXPECT_THAT(DecodeFormer(EncodeFormer(Former())), IsOkAndHolds(Former()));
  EXPECT_THAT(DecodeTried(EncodeTried(ATried())), IsOkAndHolds(ATried()));
  EXPECT_THAT(DecodeTried(EncodeTried(Tried())), IsOkAndHolds(Tried()));
}

TEST(NoteTest, ItsFormStaysAsItIs) {
  // As that of a recipe (recipe_test.cc).
  EXPECT_EQ(HashOf(EncodeRoot(ARoot())),
            "99418933bc825121e881855728f5ac2b1a9282f626a60567e3fa3a50e536ffb8");
  EXPECT_EQ(HashOf(EncodeRoot(ADeepRoot())),
            "9cbf8a1a4d1f0edbb89edd3ede9c8c1da99f70b2a46a5d978d980c9b000482fb");
  EXPECT_EQ(HashOf(EncodeFormer(AFormer())),
            "de21af251e34f880905f03f19cf0b4f909880ea298a14135949a6c85a3f3e176");
  EXPECT_EQ(HashOf(EncodeTried(ATried())),
            "a5e4bde463b986ba94a1e0b622eb22812412c521d62f8870b5ca332414b8de5f");
}

TEST(NoteTest, AnyDamageIsFound) {
  std::string root = EncodeRoot(ARoot());
  std::string former = EncodeFormer(AFormer());
  for (size_t i = 0; i < former.size(); ++i) {
    std::string damaged = former;
    damaged[i] ^= 1;
    EXPECT_THAT(DecodeFormer(damaged), StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(DecodeFormer(std::string_view(former).substr(0, i)),
                StatusIs(absl::StatusCode::kDataLoss));
    if (i >= root.size()) continue;
    damaged = root;
    damaged[i] ^= 1;
    EXPECT_THAT(DecodeRoot(damaged), StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(DecodeRoot(std::string_view(root).substr(0, i)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  std::string tried = EncodeTried(ATried());
  for (size_t i = 0; i < tried.size(); ++i) {
    std::string damaged = tried;
    damaged[i] ^= 1;
    EXPECT_THAT(DecodeTried(damaged), StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(DecodeTried(std::string_view(tried).substr(0, i)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(DecodeTried(root), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(DecodeRoot(former), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(DecodeFormer(root), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
