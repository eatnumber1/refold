// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/contents.h"

#include <array>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(PackingGroupsTest, LikeIsBesideLikeInGroupsThatFollowEachOther) {
  const std::array kThings = {
      Packable{"x/b.c", 3},  Packable{"a.h", 3},  Packable{"y/a.C", 3},
      Packable{"a.txt", 2},  Packable{"b.c", 9},  Packable{"long", 25},
      Packable{"after", 1},  Packable{"zero", 0}, Packable{"b/after", 9},
      Packable{"next.c", 1},
  };
  EXPECT_THAT(
      PackingGroups(kThings, 10),
      ElementsAre(ElementsAre(2, 0, 1), ElementsAre(3), ElementsAre(4),
                  ElementsAre(5), ElementsAre(6, 8, 7), ElementsAre(9)));
  EXPECT_THAT(PackingGroups({}, 10), IsEmpty());
}

TEST(IsSheetTest, IsByTheName) {
  EXPECT_TRUE(IsSheet("a/b.CUE"));
  EXPECT_TRUE(IsSheet("b.gdi"));
  EXPECT_TRUE(IsSheet("b.ccd"));
  EXPECT_FALSE(IsSheet("b.cue.zip"));
}

}  // namespace
}  // namespace refold
