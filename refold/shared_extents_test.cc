// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_extents.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(SharedExtentsTest, FilesWhoseExtentsOverlapAreAGroup) {
  EXPECT_THAT(GroupByExtents({}, 0), IsEmpty());
  EXPECT_THAT(GroupByExtents({}, 2), ElementsAre(0, 0));
  // Files 1 and 3 have one byte in common; 0 and 2 the same extent.
  EXPECT_THAT(GroupByExtents({{.offset = 100, .size = 10, .file = 3},
                              {.offset = 109, .size = 5, .file = 1},
                              {.offset = 50, .size = 10, .file = 0},
                              {.offset = 50, .size = 10, .file = 2}},
                             5),
              ElementsAre(1, 2, 1, 2, 0));
}

TEST(SharedExtentsTest, NextToEachOtherIsNotShared) {
  EXPECT_THAT(GroupByExtents({{.offset = 0, .size = 10, .file = 0},
                              {.offset = 10, .size = 10, .file = 1}},
                             2),
              ElementsAre(0, 0));
}

TEST(SharedExtentsTest, EachDiskIsItsOwn) {
  EXPECT_THAT(GroupByExtents({{.disk = 1, .offset = 0, .size = 9, .file = 0},
                              {.disk = 2, .offset = 0, .size = 9, .file = 1}},
                             2),
              ElementsAre(0, 0));
}

// Such as one that shares with a file outside the tree, or with itself.
TEST(SharedExtentsTest, AFileAloneIsNoGroup) {
  EXPECT_THAT(GroupByExtents({{.offset = 0, .size = 10, .file = 0},
                              {.offset = 0, .size = 10, .file = 0}},
                             1),
              ElementsAre(0));
}

TEST(SharedExtentsTest, AGroupGoesThroughAFileThatOverlapsBoth) {
  // File 2 is long, and overlaps the others, which do not meet.
  EXPECT_THAT(GroupByExtents({{.offset = 10, .size = 10, .file = 0},
                              {.offset = 30, .size = 10, .file = 1},
                              {.offset = 0, .size = 100, .file = 2}},
                             3),
              ElementsAre(1, 1, 1));
  // A chain: each overlaps the next one alone.
  EXPECT_THAT(GroupByExtents({{.offset = 0, .size = 10, .file = 2},
                              {.offset = 5, .size = 10, .file = 0},
                              {.offset = 12, .size = 10, .file = 1}},
                             3),
              ElementsAre(1, 1, 1));
  // Two groups that a later extent makes one.
  EXPECT_THAT(GroupByExtents({{.offset = 0, .size = 10, .file = 0},
                              {.offset = 0, .size = 10, .file = 3},
                              {.offset = 50, .size = 10, .file = 1},
                              {.offset = 50, .size = 10, .file = 2},
                              {.offset = 90, .size = 10, .file = 2},
                              {.offset = 90, .size = 10, .file = 3}},
                             4),
              ElementsAre(1, 1, 1, 1));
}

}  // namespace
}  // namespace refold
