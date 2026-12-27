// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program itself.

#include <sys/wait.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/planner.h"
#include "refold/store.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

struct Result {
  int status = 0;
  std::string output;
};

class RefoldTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "refold"));
  }

  absl::StatusOr<Result> Refold(std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(),
                     {"refold", absl::StrCat("--store=", root_, "/store")});
    ASSIGN_OR_RETURN(bedrock::ProgramRun run,
                     bedrock::RunProgram("refold/refold", arguments,
                                         bedrock::Capture::kStdout));
    return Result{.status = WEXITSTATUS(run.wait_status), .output = run.output};
  }

  std::string File(std::string_view text) {
    std::string path = absl::StrCat(root_, "/file");
    EXPECT_THAT(bedrock::WriteStringToFile(path, text), IsOk());
    return path;
  }
  // "abcdef", as "abc" and "def", which are stored.
  void CommitAJoin() {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(root_ + "/store", AllFunctions()));
    Planner planner(*store);
    const std::vector<PlannedPiece> kPieces(2, {.size = 3, .making = {}});
    ASSERT_OK_AND_ASSIGN(ObjectId id, planner.Add(InMemory("abcdef"), kPieces));
    ASSERT_THAT(planner.Commit(), IsOk());
    whole_ = id.Hex();
    ASSERT_OK_AND_ASSIGN(ObjectId part, IdOf(*InMemory("abc")));
    part_ = part.Hex();
  }

  std::string root_;
  std::string whole_;
  std::string part_;
};

TEST_F(RefoldTest, PutsAFileAndGivesItBack) {
  std::string path = File("some bytes");
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", path}));
  EXPECT_EQ(put.status, 0);
  EXPECT_EQ(put.output,
            absl::StrCat("{\"object\":\"", id.Hex(), "\",\"path\":\"", path,
                         "\",\"size\":10}\n"));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.status, 0);
  EXPECT_EQ(cat.output, "some bytes");
  ASSERT_OK_AND_ASSIGN(cat, Refold({"--range=5-7", "cat", id.Hex()}));
  EXPECT_EQ(cat.status, 0);
  EXPECT_EQ(cat.output, "by");
  for (std::string_view range : {"5", "7-5", "5-11", "x-7"}) {
    ASSERT_OK_AND_ASSIGN(
        cat, Refold({absl::StrCat("--range=", range), "cat", id.Hex()}));
    EXPECT_EQ(cat.status, 1) << range;
    EXPECT_EQ(cat.output, "") << range;
  }
}

TEST_F(RefoldTest, ADryRunStoresNothing) {
  // Not even a store.
  std::string path = File("abc");
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"--dry_run", "put", path}));
  EXPECT_EQ(put.status, 2);
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  path = File("not stored");
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("not stored")));
  ASSERT_OK_AND_ASSIGN(put, Refold({"--dry_run", "put", path}));
  EXPECT_EQ(put.status, 0);
  EXPECT_THAT(put.output, HasSubstr(id.Hex()));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.status, 1);
  ASSERT_OK_AND_ASSIGN(Result restore,
                       Refold({"--dry_run", "restore", whole_}));
  EXPECT_EQ(restore.status, 0);
  ASSERT_OK_AND_ASSIGN(Result explain, Refold({"explain", whole_}));
  EXPECT_THAT(explain.output, HasSubstr("\"stored\":false"));
}

TEST_F(RefoldTest, ExplainsWhatAnObjectIsMadeOf) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  ASSERT_OK_AND_ASSIGN(Result explain, Refold({"explain", whole_}));
  EXPECT_EQ(explain.status, 0);
  EXPECT_THAT(explain.output,
              AllOf(testing::StartsWith(absl::StrCat(
                        "{\"object\":\"", whole_,
                        "\",\"stored\":false,\"size\":6,\"recipe\":{"
                        "\"function\":\"join\","
                        "\"version\":1,\"parameters\":\"\",\"inputs\":[\"",
                        part_, "\"")),
                    HasSubstr(absl::StrCat("{\"object\":\"", part_,
                                           "\",\"stored\":true}\n"))));
}

TEST_F(RefoldTest, RestoresAnObject) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  ASSERT_OK_AND_ASSIGN(Result restore, Refold({"restore", whole_}));
  EXPECT_EQ(restore.status, 0);
  ASSERT_OK_AND_ASSIGN(Result explain, Refold({"explain", whole_}));
  EXPECT_THAT(explain.output, Not(HasSubstr("\"stored\":false")));
  // It has no recipe.
  ASSERT_OK_AND_ASSIGN(restore, Refold({"restore", part_}));
  EXPECT_EQ(restore.status, 1);
}

TEST_F(RefoldTest, VerifyFindsTheDamagedOnesAndGoesOn) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  ASSERT_OK_AND_ASSIGN(Result verify, Refold({"verify"}));
  EXPECT_EQ(verify.status, 0);
  EXPECT_THAT(verify.output, AllOf(HasSubstr(whole_), HasSubstr(part_),
                                   Not(HasSubstr("\"ok\":false"))));

  std::string file = absl::StrCat(root_, "/store/objects/", part_.substr(0, 2),
                                  "/", part_.substr(2));
  ASSERT_THAT(bedrock::syscalls::unlink(file), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(file, "abd"), IsOk());
  ASSERT_OK_AND_ASSIGN(verify, Refold({"verify"}));
  EXPECT_EQ(verify.status, 1);
  EXPECT_THAT(verify.output,
              AllOf(HasSubstr(absl::StrCat(whole_, "\",\"ok\":false")),
                    HasSubstr(absl::StrCat(part_, "\",\"ok\":false")),
                    HasSubstr("\"ok\":true")));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", part_}));
  EXPECT_EQ(cat.status, 1);
}

TEST_F(RefoldTest, RecompressesADiscAndGivesItsFilesBack) {
  const std::string kDiscs = "refold/testonly/discs/";
  ASSERT_OK_AND_ASSIGN(std::string image,
                       bedrock::ReadFileToString(kDiscs + "full.bin"));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(image)));
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kDiscs + "none.cue",
                                              kDiscs + "full.cue"}));
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(
      result.output,
      AllOf(HasSubstr(absl::StrCat("{\"disc\":\"", kDiscs,
                                   "none.cue\",\"ok\":false,\"error\":")),
            HasSubstr(absl::StrCat(
                "{\"object\":\"", id.Hex(),
                "\",\"name\":\"full.bin\",\"size\":", image.size(), "}\n")),
            HasSubstr(absl::StrCat("{\"disc\":\"", kDiscs,
                                   "full.cue\",\"ok\":true,\"size\":")),
            testing::EndsWith(absl::StrCat(",\"rebuilt_size\":", image.size(),
                                           ",\"missing\":[]}\n"))));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_TRUE(cat.output == image);
  ASSERT_OK_AND_ASSIGN(cat, Refold({"--range=100000-100010", "cat", id.Hex()}));
  EXPECT_EQ(cat.output, image.substr(100'000, 10));
  ASSERT_OK_AND_ASSIGN(Result restore, Refold({"restore", id.Hex()}));
  EXPECT_EQ(restore.status, 0);
  ASSERT_OK_AND_ASSIGN(Result verify, Refold({"verify"}));
  EXPECT_EQ(verify.status, 0);
}

TEST_F(RefoldTest, SaysWhenItIsNotUnderstood) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{}, {"tidy"}, {"cat"}}) {
    ASSERT_OK_AND_ASSIGN(Result result, Refold(arguments));
    EXPECT_EQ(result.status, 2);
  }
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", "abc"}));
  EXPECT_EQ(cat.status, 1);
}

}  // namespace
}  // namespace refold
