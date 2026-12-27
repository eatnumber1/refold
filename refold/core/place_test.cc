// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/place.h"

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

Place APlace() {
  Place place = {.object = {},
                 .size = 7,
                 .modified_seconds = -5,
                 .modified_nanoseconds = 999'999'999,
                 .path = "/a/\xFF/b\n"};
  place.object.hash.front() = 1;
  return place;
}

TEST(PlaceTest, ComesBackFromItsBytes) {
  EXPECT_THAT(DecodePlace(EncodePlace(APlace())), IsOkAndHolds(APlace()));
  EXPECT_THAT(DecodePlace(EncodePlace(Place())), IsOkAndHolds(Place()));
}

TEST(PlaceTest, ItsFormStaysAsItIs) {
  // As that of a recipe (recipe_test.cc).
  Blake3 hash;
  hash.Update(bedrock::BlobOf(EncodePlace(APlace())));
  EXPECT_EQ(ObjectId{.hash = hash.Digest()}.Hex(),
            "9bc06fae4c6cd3e4eb1d5bebc8e25d5b4fb1aa9eb4e05a053c1b892b188d183f");
}

TEST(PlaceTest, AnyDamageIsFound) {
  std::string bytes = EncodePlace(APlace());
  for (size_t i = 0; i < bytes.size(); ++i) {
    std::string damaged = bytes;
    damaged[i] ^= 1;
    EXPECT_THAT(DecodePlace(damaged), StatusIs(absl::StatusCode::kDataLoss))
        << i;
    EXPECT_THAT(DecodePlace(std::string_view(bytes).substr(0, i)),
                StatusIs(absl::StatusCode::kDataLoss))
        << i;
  }
}

}  // namespace
}  // namespace refold
