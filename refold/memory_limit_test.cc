// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: none was tried, as this is which files are read, and what the
// kernel writes in them.
#include "refold/memory_limit.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/whole_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::Gt;

class MemoryLimitTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "limit"));
    for (std::string_view directory :
         {"/proc", "/proc/self", "/sys", "/sys/fs", "/sys/fs/cgroup",
          "/sys/fs/cgroup/a", "/sys/fs/cgroup/a/b"}) {
      ASSERT_THAT(
          bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd,
                                     absl::StrCat(root_, directory), 0700),
          IsOk());
    }
    ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/proc/self/cgroup",
                                           "1:name=systemd:/other\n0::/a/b\n"),
                IsOk());
  }
  void Allow(std::string_view group, std::string_view limit) {
    ASSERT_THAT(
        bedrock::WriteStringToFile(
            absl::StrCat(root_, "/sys/fs/cgroup", group, "/memory.max"), limit),
        IsOk());
  }

  std::string root_;
};

TEST_F(MemoryLimitTest, TheLeastOfTheGroupsCounts) {
  uint64_t all = MemoryLimit(root_);
  EXPECT_THAT(all, Gt(uint64_t{1} << 20));
  Allow("/a/b", "max\n");
  EXPECT_THAT(MemoryLimit(root_), Eq(all));
  Allow("/a", "8192\n");
  EXPECT_THAT(MemoryLimit(root_), Eq(8192U));
  Allow("/a/b", "4096\n");
  EXPECT_THAT(MemoryLimit(root_), Eq(4096U));
  // The first group that a container sees.
  Allow("", "1024\n");
  EXPECT_THAT(MemoryLimit(root_), Eq(1024U));
}

}  // namespace
}  // namespace refold
