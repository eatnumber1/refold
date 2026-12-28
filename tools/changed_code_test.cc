// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/changed_code.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

// AFunction reads @table and @text, writes to @count, and calls @Outside and
// @_Z4Stepi. BFunction does nothing.
constexpr std::string_view kModule = R"(source_filename = "llvm-link"

%struct.Pair = type { i32, i64 }

@table = internal constant [2 x i32] [i32 1, i32 2], align 4
@.str.7 = private unnamed_addr constant [3 x i8] c"a;\00", align 1
@.str.8 = private unnamed_addr constant [3 x i8] c"a;\00", align 1
@count = internal global i32 0, align 4
@total = internal global i32 0, align 4
@.constant = private unnamed_addr constant { ptr, i32 } { ptr @.str.7, i32 12 }
@_ZTS1A = linkonce_odr constant [3 x i8] c"1A\00", align 1

define void @_ZN6refold12AllFunctionsEv() #0 {
  call void @_ZN6refold9AFunctionEv()
  call void @_ZN6refold9BFunctionEv()
  ret void
}

; Function Attrs: nounwind
define void @_ZN6refold9AFunctionEv() #0 {
  %1 = alloca %struct.Pair, align 8
  %2 = load i32, ptr @table, align 4
  %3 = call i32 @_Z4Stepi(i32 %2)
  %4 = icmp eq i32 %3, 0
  br i1 %4, label %5, label %6

5:                                                ; preds = %0
  store i32 %3, ptr @count, align 4
  call void @Outside(ptr @.str.7, ptr @.str.8, ptr @.constant, ptr @_ZTS1A)
  br label %6

6:                                                ; preds = %5, %0
  store i32 %3, ptr @count, align 4, !range !0
  ret void
}

define linkonce_odr i32 @_Z4Stepi(i32 %0) #0 comdat {
  %2 = add i32 %0, 1
  ret i32 %2
}

define void @_ZN6refold9BFunctionEv() #0 {
  ret void
}

define void @_ZN6refold9CFunctionEv() #0 {
  %1 = call i32 @_Z4Stepi(i32 7)
  ret void
}

declare void @Outside(ptr, ptr, ptr, ptr) #1

attributes #0 = { nounwind }
attributes #1 = { "x"="y" }

!0 = !{i32 0, i32 9}
)";

std::string With(
    std::vector<std::pair<std::string_view, std::string_view>> changes) {
  std::string module(kModule);
  for (const auto &[from, to] : changes) {
    EXPECT_NE(absl::StrReplaceAll(module, {{from, to}}), module) << from;
    absl::StrReplaceAll({{from, to}}, &module);
  }
  return module;
}

TEST(ChangedCodeTest, FindsTheFunctionsThatAllFunctionsNames) {
  EXPECT_THAT(FunctionsIn(kModule),
              IsOkAndHolds(ElementsAre("AFunction", "BFunction")));
}

TEST(ChangedCodeTest, WhatDoesTheSameIsTheSame) {
  for (const std::string &now : {
           std::string(kModule),
           // Other names, numbers and lines.
           With({{"@_Z4Stepi", "@_Z7AddsOnei"}}),
           With({{"@table", "@numbers"}, {"%struct.Pair", "%\"class.A B\""}}),
           With({{"@.str.7", "@.str.9"}, {"#1", "#5"}, {"!0", "!3"}}),
           With({{"%5", "%50"}, {"\n5:", "\n50:"}}),
           With({{"i32 12 }", "i32 13 }"}}),
           With({{"c\"1A\\00\"", "c\"1B\\00\""}}),
           With({{"; preds = %0", "; none"}}),
           // One constant for two that say the same.
           With({{"@Outside(ptr @.str.7, ptr @.str.8",
                  "@Outside(ptr @.str.7, ptr @.str.7"}}),
           With({{"define linkonce_odr i32 @_Z4Stepi(i32 %0) #0 comdat",
                  "define internal i32 @_Z4Stepi(i32 %0) #0"}}),
           // What AFunction does not reach.
           With({{"i32 7", "i32 8"},
                 {"\n  ret void\n}\n\ndefine void @_ZN6refold9C",
                  "\n  %2 = alloca i32\n  ret void\n}\n\ndefine void "
                  "@_ZN6refold9C"}}),
       }) {
    EXPECT_THAT(ChangedCode(kModule, now, {"AFunction"}, {"BFunction"}),
                IsOkAndHolds(""))
        << now;
  }
}

TEST(ChangedCodeTest, FindsEachPartThatChanged) {
  struct Case {
    std::string now;
    std::string_view changes;
  };
  for (const auto &[now, changes] : std::vector<Case>{
           {With({{"add i32 %0, 1", "add i32 %0, 2"}}),
            "Step(int) changed: AFunction\n"},
           {With({{"add i32 %0, 1", "add i32 1, %0"}}),
            "Step(int) changed: AFunction\n"},
           // Under another name too.
           {With({{"@_Z4Stepi", "@_Z4Jumpi"}, {"= add", "= sub"}}),
            "Step(int) -> Jump(int) changed: AFunction\n"},
           {With({{"[i32 1, i32 2]", "[i32 1, i32 3]"}}),
            "@table changed: AFunction\n"},
           {With({{".8 = private unnamed_addr constant [3 x i8] c\"a;",
                   ".8 = private unnamed_addr constant [3 x i8] c\"b;"}}),
            "@.str.8 changed: AFunction\n"},
           {With({{"{ i32, i64 }", "{ i64, i64 }"}}),
            "%struct.Pair changed: AFunction\n"},
           {With({{"!{i32 0, i32 9}", "!{i32 0, i32 8}"}}),
            "!0 changed: AFunction\n"},
           {With({{"@Outside", "@Inside"}}),
            "@Outside -> @Inside changed: AFunction\n"},
           {With({{"label %5, label %6", "label %6, label %5"}}),
            "refold::AFunction() changed: AFunction\n"},
           // Two variables where one was.
           {With({{"store i32 %3, ptr @count, align 4, !",
                   "store i32 %3, ptr @total, align 4, !"}}),
            "@count changed: AFunction\n"},
           // All of what changed, not only the first.
           {With({{"icmp eq", "icmp ne"}, {"= add", "= sub"}}),
            "Step(int) changed: AFunction\n"
            "refold::AFunction() changed: AFunction\n"},
           {With({{"{ nounwind }", "{ nounwind strictfp }"}}),
            "Step(int) changed: AFunction\n"
            "refold::AFunction() changed: AFunction\n"
            "refold::BFunction() changed: BFunction\n"},
       }) {
    EXPECT_THAT(ChangedCode(kModule, now, {"AFunction", "BFunction"}, {}),
                IsOkAndHolds(changes));
  }
}

TEST(ChangedCodeTest, AFunctionMayNotGo) {
  EXPECT_THAT(
      ChangedCode(kModule,
                  With({{"  call void @_ZN6refold9AFunctionEv()\n", ""}}),
                  {"AFunction", "BFunction"}, {}),
      IsOkAndHolds(
          "AFunction is gone from AllFunctions, or is given something else\n"));
  EXPECT_THAT(
      ChangedCode(kModule, With({{"9BFunction", "9DFunction"}}),
                  {"AFunction", "BFunction"}, {}),
      IsOkAndHolds(
          "BFunction is gone from AllFunctions, or is given something else\n"));
}

// How it is called is not compared.
TEST(ChangedCodeTest, AFunctionMayBeGivenOnlyAText) {
  std::string now = With({{"AFunctionEv()", "AFunctionEi(i32 2)"}});
  EXPECT_THAT(ChangedCode(kModule, now, {"AFunction"}, {"BFunction"}),
              IsOkAndHolds("AFunction is gone from AllFunctions, or is given "
                           "something else\n"));
  EXPECT_THAT(ChangedCode(now, now, {"AFunction"}, {"BFunction"}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ChangedCodeTest, EachFunctionIsFrozenOrNot) {
  EXPECT_THAT(ChangedCode(kModule, kModule, {"AFunction"}, {}),
              IsOkAndHolds("BFunction is not said to be frozen or not\n"));
}

// Else a change of it would not be seen.
TEST(ChangedCodeTest, WhatIsRefoldsOwnMustBeThere) {
  for (const auto &[symbol, name] :
       {std::pair("@_ZN6refold4PartEv", "refold::Part()"),
        std::pair("@_ZNK6refold4Part3GetEv", "refold::Part::Get() const")}) {
    std::string module = With({{"@Outside", symbol}});
    EXPECT_THAT(ChangedCode(module, module, {"AFunction"}, {"BFunction"}),
                IsOkAndHolds(absl::StrCat(name, " changed: AFunction\n")));
  }
}

TEST(ChangedCodeTest, RefusesWhatItCannotCompare) {
  EXPECT_THAT(ChangedCode(kModule, kModule, {"DFunction"}, {}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  for (const std::string &module :
       {With({{"12AllFunctions", "12NoFunctions"}}),
        With({{"%struct.Pair", "%0"}}), With({{"@total", "@count"}}),
        std::string("define void @f() {\n")}) {
    EXPECT_THAT(ChangedCode(kModule, module, {"AFunction"}, {"BFunction"}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << module;
    EXPECT_THAT(FunctionsIn(module),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

// changed_functions.cc compiled as it is, with what makes no difference, and
// with a change of what a virtual function calls.
TEST(ChangedCodeTest, TheRuleComparesWhatClangMakes) {
  EXPECT_THAT(bedrock::ReadFileToString("tools/code_itself.txt"),
              IsOkAndHolds(""));
  EXPECT_THAT(bedrock::ReadFileToString("tools/code_same.txt"),
              IsOkAndHolds(""));
  EXPECT_THAT(
      bedrock::ReadFileToString("tools/code_changed.txt"),
      IsOkAndHolds("refold::(anonymous namespace)::Mix(unsigned int) changed: "
                   "MixFunction\n"));
}

}  // namespace
}  // namespace refold
