// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/reach.h"

#include <cstdint>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

ObjectId Id(uint8_t number) {
  ObjectId id;
  id.hash.front() = number;
  return id;
}

absl::StatusOr<bool> Search(
    const std::vector<ObjectId> &from, const ObjectId &target,
    const absl::flat_hash_map<ObjectId, std::vector<ObjectId>> &recipes) {
  return Reaches(
      from, target,
      [&](const ObjectId &id) -> absl::StatusOr<std::vector<ObjectId>> {
        if (id == Id(99)) return absl::DataLossError("damaged");
        auto inputs = recipes.find(id);
        if (inputs == recipes.end()) return std::vector<ObjectId>();
        return inputs->second;
      });
}

TEST(ReachesTest, FindsATargetAtAnyDepth) {
  EXPECT_THAT(Search({Id(1)}, Id(1), {}), IsOkAndHolds(true));
  EXPECT_THAT(Search({Id(1), Id(2)}, Id(2), {}), IsOkAndHolds(true));
  EXPECT_THAT(
      Search(
          {Id(1)}, Id(4),
          {{Id(1), {Id(2), Id(5)}}, {Id(2), {Id(3)}}, {Id(3), {Id(5), Id(4)}}}),
      IsOkAndHolds(true));
}

TEST(ReachesTest, SaysNoWhereThereIsNoWay) {
  EXPECT_THAT(Search({}, Id(1), {}), IsOkAndHolds(false));
  // Two ways to 3, and the target needs 1, not the reverse.
  EXPECT_THAT(Search({Id(1), Id(2)}, Id(4),
                     {{Id(1), {Id(3)}}, {Id(2), {Id(3)}}, {Id(4), {Id(1)}}}),
              IsOkAndHolds(false));
}

TEST(ReachesTest, EndsInACircleThatIsThereAlready) {
  EXPECT_THAT(Search({Id(1)}, Id(4), {{Id(1), {Id(2)}}, {Id(2), {Id(1)}}}),
              IsOkAndHolds(false));
}

TEST(ReachesTest, ARecipeThatCannotBeReadIsAnError) {
  EXPECT_THAT(Search({Id(1)}, Id(4), {{Id(1), {Id(99)}}}),
              StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
