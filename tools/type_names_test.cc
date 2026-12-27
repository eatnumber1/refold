// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/type_names.h"

#include <sys/wait.h>

#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::StartsWith;

TEST(TypeNamesTest, FindsOnlyTheTypesThatTheLinkerMixesUp) {
  std::set<DefinedType> types;
  for (const char *list :
       {"tools/shared_name_1.types", "tools/shared_name_2.types"}) {
    ASSERT_OK_AND_ASSIGN(std::string lines, bedrock::ReadFileToString(list));
    ASSERT_TRUE(ParseTypes(lines, types));
    EXPECT_THAT(lines,
                HasSubstr("shared_name::Same\ttools/shared_name.h\t8\t4\n"));
  }
  EXPECT_THAT(
      SharedNames(types),
      ElementsAre(
          AllOf(StartsWith("shared_name::Clash has "),
                HasSubstr("4 bytes at tools/shared_name_1.cc:7"),
                HasSubstr("8 bytes at tools/shared_name_2.cc:7")),
          StartsWith("shared_name::ClashingEnum has "),
          StartsWith("shared_name::ClashingTypedef has "),
          StartsWith("shared_name::Pair<shared_name::OnlyAnArgument> has ")));
}

// What shared_names_test runs, on the lists of a target that has both files
// below it.
TEST(TypeNamesTest, TheProgramFailsForWhatIsBelowATarget) {
  const char *lists = std::getenv("LISTS");
  ASSERT_NE(lists, nullptr);
  std::vector<std::string> command = {"tools/shared_names"};
  for (std::string_view list : absl::StrSplit(lists, ' ')) {
    command.emplace_back(list);
  }
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(command[0], command, bedrock::Capture::kOutput));
  ASSERT_TRUE(WIFEXITED(run.wait_status));
  EXPECT_EQ(WEXITSTATUS(run.wait_status), 1);
  EXPECT_THAT(run.output, HasSubstr("shared_name::Clash has "));
}

TEST(TypeNamesTest, WhatIsNoListIsRefused) {
  std::set<DefinedType> types;
  EXPECT_TRUE(ParseTypes("a\tb.h\t1\t2\n", types));
  EXPECT_THAT(types, ElementsAre(DefinedType{
                         .name = "a", .file = "b.h", .line = 1, .size = 2}));
  EXPECT_FALSE(ParseTypes("a\tb.h\t1\n", types));
  EXPECT_FALSE(ParseTypes("a\tb.h\tx\t2\n", types));
}

}  // namespace
}  // namespace refold
