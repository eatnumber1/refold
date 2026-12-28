// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/recipe.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/encoding.h"
#include "refold/hash.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

ObjectId IdWith(uint8_t first) {
  ObjectId id;
  id.hash.front() = first;
  id.hash.back() = 0xAB;
  return id;
}

Recipe ARecipe() {
  return {.object = IdWith(1),
          .size = uint64_t{1} << 40,
          .function = "a function",
          .version = 7,
          .parameters = std::string("\0\xFF parameters", 13),
          .inputs = {IdWith(2), IdWith(3), IdWith(2)},
          .input_sizes = {5, uint64_t{1} << 50, 0},
          .proved_by = "a version"};
}

std::string HexOfHash(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return ObjectId{.hash = hash.Digest()}.Hex();
}

TEST(ObjectIdTest, IsReadBackFromHexadecimalAndFromNothingElse) {
  std::string hex = IdWith(0xC0).Hex();
  EXPECT_EQ(hex.size(), 64);
  EXPECT_EQ(hex.substr(0, 4), "c000");
  EXPECT_EQ(ObjectId::FromHex(hex), IdWith(0xC0));
  EXPECT_EQ(ObjectId::FromHex(hex.substr(1)), std::nullopt);
  EXPECT_EQ(ObjectId::FromHex(hex + "00"), std::nullopt);
  EXPECT_EQ(ObjectId::FromHex("C" + hex.substr(1)), std::nullopt);
  EXPECT_EQ(ObjectId::FromHex("x" + hex.substr(1)), std::nullopt);
}

TEST(RecipeTest, ComesBackFromItsBytes) {
  EXPECT_THAT(DecodeRecipe(EncodeRecipe(ARecipe())), IsOkAndHolds(ARecipe()));
  EXPECT_THAT(DecodeRecipe(EncodeRecipe(Recipe())), IsOkAndHolds(Recipe()));
}

TEST(RecipeTest, ItsFormStaysAsItIs) {
  // If this fails, no store that there is can be read any more: a change needs
  // a new number in the magic, and code that reads the old form too.
  EXPECT_EQ(HexOfHash(EncodeRecipe(ARecipe())),
            "5019d7bd36d2aef4ccccefcfb2d7e9844b59f4d034680b46f103ace4e734684e");
}

// No proof: crux-llvm would have to follow a hash, as below.
TEST(RecipeTest, TheFormBeforeIsStillRead) {
  Recipe recipe = ARecipe();
  std::string bytes = "refold recipe 2\n";
  AppendId(bytes, recipe.object);
  AppendNumber(bytes, recipe.size);
  AppendText(bytes, recipe.function);
  AppendNumber(bytes, recipe.version);
  AppendText(bytes, recipe.parameters);
  AppendText(bytes, recipe.proved_by);
  AppendNumber(bytes, recipe.inputs.size());
  for (const ObjectId &input : recipe.inputs) AppendId(bytes, input);
  AppendHash(bytes);
  // Of what refold wrote then.
  EXPECT_EQ(HexOfHash(bytes),
            "88d3fea798991cacec79237f86aeecf6a1790d1710a6f1d574b37599d31e002a");
  // It did not have the sizes.
  recipe.input_sizes = {0, 0, 0};
  EXPECT_THAT(DecodeRecipe(bytes), IsOkAndHolds(recipe));
}

// No proof: crux-llvm would have to follow the hash of 8 MiB.
TEST(RecipeTest, HasALargestLength) {
  Recipe recipe = ARecipe();
  recipe.parameters.append(kMostRecipeBytes - EncodeRecipe(recipe).size(), 'a');
  std::string bytes = EncodeRecipe(recipe);
  ASSERT_EQ(bytes.size(), kMostRecipeBytes);
  EXPECT_THAT(DecodeRecipe(bytes), IsOkAndHolds(recipe));
  recipe.parameters += 'a';
  EXPECT_THAT(DecodeRecipe(EncodeRecipe(recipe)),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(RecipeTest, AnyDamageIsFound) {
  std::string bytes = EncodeRecipe(ARecipe());
  for (size_t i = 0; i < bytes.size(); ++i) {
    std::string damaged = bytes;
    damaged[i] ^= 1;
    EXPECT_THAT(DecodeRecipe(damaged), StatusIs(absl::StatusCode::kDataLoss))
        << i;
    EXPECT_THAT(DecodeRecipe(std::string_view(bytes).substr(0, i)),
                StatusIs(absl::StatusCode::kDataLoss))
        << i;
  }
  EXPECT_THAT(DecodeRecipe(bytes + "x"), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
