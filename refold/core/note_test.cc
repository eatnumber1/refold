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
Former AFormer() {
  return {.object = AnId(1),
          .has_bytes = true,
          .recipe = Recipe{.object = AnId(1),
                           .size = 3,
                           .function = "f",
                           .version = 2,
                           .parameters = std::string("\0p", 2),
                           .inputs = {AnId(2), AnId(3)},
                           .proved_by = "me"}};
}
std::string HashOf(std::string_view text) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(text));
  return ObjectId{.hash = hash.Digest()}.Hex();
}

TEST(NoteTest, ComesBackFromItsBytes) {
  EXPECT_THAT(DecodeRoot(EncodeRoot(ARoot())), IsOkAndHolds(ARoot()));
  EXPECT_THAT(DecodeRoot(EncodeRoot(Root())), IsOkAndHolds(Root()));
  EXPECT_THAT(DecodeFormer(EncodeFormer(AFormer())), IsOkAndHolds(AFormer()));
  EXPECT_THAT(DecodeFormer(EncodeFormer(Former())), IsOkAndHolds(Former()));
}

TEST(NoteTest, ItsFormStaysAsItIs) {
  // As that of a recipe (recipe_test.cc).
  EXPECT_EQ(HashOf(EncodeRoot(ARoot())),
            "99418933bc825121e881855728f5ac2b1a9282f626a60567e3fa3a50e536ffb8");
  EXPECT_EQ(HashOf(EncodeFormer(AFormer())),
            "31a45afede73547db002525ea75700187515625d056322fdb5dc05690877e709");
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
  EXPECT_THAT(DecodeRoot(former), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(DecodeFormer(root), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
