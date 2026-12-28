// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/source_hashes.h"

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsSupersetOf;
using ::testing::Key;
using ::testing::Matcher;
using ::testing::Not;

constexpr std::string_view kLines =
    "library //a:a\ndep //a:b\ndep //absl\nword \"-O2\"\nfile x\nfile y\n"
    "library //a:b\nword \"srcs z\"\n";

absl::StatusOr<SourceHashes> Hash(std::string_view lines,
                                  std::map<std::string, std::string> files) {
  return HashSources(
      lines, [&files](const std::string &path) -> absl::StatusOr<std::string> {
        auto found = files.find(path);
        if (found == files.end()) return absl::NotFoundError(path);
        return found->second;
      });
}

TEST(SourceHashesTest, AChangeOfALibraryChangesItsHashAlone) {
  ASSERT_OK_AND_ASSIGN(SourceHashes before,
                       Hash(kLines, {{"x", "ab"}, {"y", "c"}}));
  ASSERT_THAT(before, ElementsAre(Key("//a:a"), Key("//a:b")));
  EXPECT_THAT(before["//a:a"].deps, ElementsAre("//a:b"));

  // The same text in all, but in other files.
  ASSERT_OK_AND_ASSIGN(SourceHashes moved,
                       Hash(kLines, {{"x", "a"}, {"y", "bc"}}));
  EXPECT_NE(moved["//a:a"].hash, before["//a:a"].hash);
  EXPECT_EQ(moved["//a:b"], before["//a:b"]);

  for (const auto &[from, to] :
       {std::pair("-O2", "-O3"), std::pair("//absl", "//absl2")}) {
    ASSERT_OK_AND_ASSIGN(SourceHashes other,
                         Hash(absl::StrReplaceAll(kLines, {{from, to}}),
                              {{"x", "ab"}, {"y", "c"}}));
    EXPECT_NE(other["//a:a"].hash, before["//a:a"].hash) << to;
    EXPECT_EQ(other["//a:b"], before["//a:b"]);
  }
}

TEST(SourceHashesTest, RefusesWhatItCannotHash) {
  EXPECT_THAT(Hash(kLines, {{"x", "ab"}}),
              StatusIs(absl::StatusCode::kNotFound));
  for (std::string_view lines : {"word \"x\"\n", "library //a:a\nwhat\n",
                                 "library //a:a\nlibrary //a:a\n"}) {
    EXPECT_THAT(Hash(lines, {}), StatusIs(absl::StatusCode::kInvalidArgument))
        << lines;
  }
}

TEST(SourceHashesTest, ReadsWhatItWrote) {
  ASSERT_OK_AND_ASSIGN(SourceHashes hashes,
                       Hash(kLines, {{"x", "ab"}, {"y", "c"}}));
  std::string text = FormatHashes(hashes);
  EXPECT_THAT(ParseHashes("# Nothing.\n" + text), IsOkAndHolds(hashes));
  EXPECT_THAT(ParseHashes(text + text),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseHashes("1234 //a:a\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SourceHashesTest, WhatIsFrozenMustStay) {
  EXPECT_EQ(
      ChangedSources({{"//a:a", {"1"}}, {"//a:b", {"2"}}, {"//a:c", {"3"}}},
                     {{"//a:a", {"1"}}, {"//a:b", {"4"}}}),
      "//a:b changed: 4 //a:b\n//a:c is gone\n");
  EXPECT_EQ(ChangedSources({}, {{"//a:a", {"1"}}}), "");
}

// Also one that no frozen library needs: refold's own are not among them.
TEST(SourceHashesTest, AllMustBeFrozenOnceOneIs) {
  SourceHashes now = {{"//a:a", {"1", {"//a:b"}}}, {"//a:b", {"2"}}};
  EXPECT_EQ(ChangedSources({{"//a:a", {"1", {"//a:b"}}}}, now),
            "//a:b is not frozen: 2 //a:b\n");
  EXPECT_EQ(ChangedSources({{"//a:b", {"2"}}}, now),
            "//a:a is not frozen: 1 //a:a //a:b\n");
  EXPECT_EQ(ChangedSources(now, now), "");
}

// What the rule gives the program for the targets hashed* of BUILD.bazel.
TEST(SourceHashesTest, HashesAllThatALibraryIsMadeOf) {
  ASSERT_OK_AND_ASSIGN(std::string text, bedrock::ReadFileToString(
                                             "tools/hashed_libraries.lines"));
  std::map<std::string, std::vector<std::string>> libraries;
  std::vector<std::string> *lines = nullptr;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&line, "library ")) {
      lines = &libraries[std::string(line)];
    } else {
      ASSERT_NE(lines, nullptr);
      lines->emplace_back(line);
    }
  }
  // Nothing of what is below absl's.
  ASSERT_THAT(libraries, ElementsAre(Key("@@//tools:hashed"),
                                     Key("@@//tools:hashed_below")));
  EXPECT_THAT(
      libraries["@@//tools:hashed"],
      IsSupersetOf<Matcher<std::string>>({
          Eq("dep @@//tools:hashed_below"),
          Eq("dep @@abseil-cpp+//absl/strings:strings"),
          Eq("word \"linkopt -Wl,-O1\""),
          Eq("word \"srcs tools/shared_name_1.cc\""),
          Eq("file tools/shared_name_1.cc"),
          Eq("file tools/shared_name.h"),
          Eq("file tools/built_main.cc"),
          Eq("file tools/verdict_main.cc"),
          // Its own options, those of what is below it and those of .bazelrc.
          AllOf(HasSubstr("\"-DOF_COPTS\""), HasSubstr("\"-DLOCAL\""),
                HasSubstr("\"-DBELOW\""), HasSubstr("\"-ffp-contract=off\""),
                // This one is there for one file.
                HasSubstr("\"-ferror-limit=0\""),
                Not(HasSubstr("\"-Weverything\"")), HasSubstr("BIN/")),
      }));
}

// The lines make the hashes.
TEST(SourceHashesTest, TheRuleHashesWhatItGathers) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       bedrock::ReadFileToString("tools/hashed_libraries.txt"));
  ASSERT_OK_AND_ASSIGN(SourceHashes hashes, ParseHashes(text));
  ASSERT_THAT(hashes, ElementsAre(Key("@@//tools:hashed"),
                                  Key("@@//tools:hashed_below")));
  EXPECT_THAT(hashes["@@//tools:hashed"].deps,
              ElementsAre("@@//tools:hashed_below"));
}

TEST(SourceHashesTest, TheRuleLeavesOutWhatIsNotBorrowed) {
  EXPECT_THAT(bedrock::ReadFileToString("tools/hashed_borrowed.txt"),
              IsOkAndHolds(""));
  ASSERT_OK_AND_ASSIGN(std::string text, bedrock::ReadFileToString(
                                             "tools/hashed_with_borrowed.txt"));
  ASSERT_OK_AND_ASSIGN(SourceHashes hashes, ParseHashes(text));
  EXPECT_THAT(hashes, ElementsAre(Key("@@zlib+//:z")));
}

}  // namespace
}  // namespace refold
