// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mounts.h"

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::SizeIs;

TEST(MountsTest, HasTheTypeAndAllOptionsOfEachMount) {
  ASSERT_OK_AND_ASSIGN(
      auto mounts,
      ParseMountinfo(
          "36 35 98:0 /a /b rw,noatime master:1 shared:2 - ext3 "
          "/dev/root rw,errors=continue\n"
          "37 36 0:42 / /b/c\\040d ro - btrfs  rw,compress=zstd:3\n"));
  ASSERT_THAT(mounts, SizeIs(2));
  EXPECT_EQ(mounts[36].major, 98);
  EXPECT_EQ(mounts[36].minor, 0);
  EXPECT_EQ(mounts[36].type, "ext3");
  EXPECT_EQ(mounts[36].options, "rw,noatime,rw,errors=continue");
  EXPECT_EQ(mounts[37].major, 0);
  EXPECT_EQ(mounts[37].minor, 42);
  EXPECT_EQ(mounts[37].type, "btrfs");
  EXPECT_EQ(mounts[37].options, "ro,rw,compress=zstd:3");
}

// One that has nothing to do with the tree must not keep it from being read.
TEST(MountsTest, OptionsMayHaveSpaces) {
  ASSERT_OK_AND_ASSIGN(
      auto mounts,
      ParseMountinfo(
          "1 0 0:5 / /c rw - 9p C:\\ rw,path=C:\\Program Files\\x\n"));
  EXPECT_EQ(mounts[1].type, "9p");
  EXPECT_EQ(mounts[1].options, "rw,rw,path=C:\\Program Files\\x");
}

TEST(MountsTest, RefusesALineThatItDoesNotUnderstand) {
  for (const char *line :
       {"36", "36 35 98:0 /a /b rw master:1 ext3 root rw",
        "36 35 98:0 /a /b rw - ext3 root", "x 35 98:0 /a /b rw - ext3 root rw",
        "36 35 98 /a /b rw - ext3 root rw",
        "36 35 98:x /a /b rw - ext3 root rw"}) {
    EXPECT_THAT(ParseMountinfo(line),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << line;
  }
}

}  // namespace
}  // namespace refold
