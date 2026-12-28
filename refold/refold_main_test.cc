// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program itself.

#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
#include "nlohmann/json.hpp"
#include "refold/core/bytes.h"
#include "refold/core/manifest.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/planner.h"
#include "refold/store.h"
#include "refold/testonly/real_iso.h"
#include "refold/testonly/real_tar.h"
#include "refold/testonly/real_zip.h"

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

  absl::StatusOr<Result> Refold(
      std::vector<std::string> arguments,
      const std::string &program = "refold/refold_for_tests") {
    arguments.insert(arguments.begin(),
                     {"refold", absl::StrCat("--store=", root_, "/store")});
    ASSIGN_OR_RETURN(
        bedrock::ProgramRun run,
        bedrock::RunProgram(program, arguments, bedrock::Capture::kStdout));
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
                         Store::Open(root_ + "/store", AllFunctions(root_)));
    Planner planner(*store);
    const std::vector<PlannedPiece> kPieces(2, {.size = 3, .making = {}});
    std::unique_ptr<const Bytes> file = InMemory("abcdef");
    ASSERT_OK_AND_ASSIGN(ObjectId id, planner.Add(*file, kPieces));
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

TEST_F(RefoldTest, IngestsATree) {
  std::string tree = absl::StrCat(root_, "/tree");
  ASSERT_THAT(bedrock::MakeDirectory(tree), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/file", "some bytes"), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }
  ASSERT_OK_AND_ASSIGN(Result dry, Refold({"--dry_run", "ingest", tree}));
  EXPECT_EQ(dry.status, 0);
  ASSERT_OK_AND_ASSIGN(Result verify, Refold({"verify"}));
  EXPECT_EQ(verify.output, "");
  ASSERT_OK_AND_ASSIGN(Result ingest, Refold({"ingest", tree}));
  EXPECT_EQ(ingest.status, 0);
  EXPECT_EQ(ingest.output, dry.output);

  constexpr size_t kHexSize = 64;
  std::string start = absl::StrCat("{\"tree\":\"", tree, "\",\"manifest\":\"");
  ASSERT_THAT(ingest.output, testing::StartsWith(start));
  EXPECT_THAT(ingest.output, HasSubstr("\"inodes\":2,\"size\":10,"));
  std::optional<ObjectId> id =
      ObjectId::FromHex(ingest.output.substr(start.size(), kHexSize));
  ASSERT_TRUE(id.has_value());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                       Store::Open(root_ + "/store", AllFunctions(root_)));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, store->Get(*id));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Manifest> manifest,
                       Manifest::Open(std::move(bytes)));
  ASSERT_THAT(manifest->CheckWhole(), IsOk());
  ASSERT_OK_AND_ASSIGN(Manifest::Found root, manifest->Get(Manifest::kRoot));
  ASSERT_OK_AND_ASSIGN(std::optional<uint64_t> file,
                       manifest->Find(root, "file"));
  ASSERT_TRUE(file.has_value());
  ASSERT_OK_AND_ASSIGN(Manifest::Found found, manifest->Get(*file));
  ASSERT_TRUE(found.inode.content.has_value());
  ASSERT_OK_AND_ASSIGN(bytes, store->Get(*found.inode.content));
  EXPECT_THAT(ReadAll(*bytes), absl_testing::IsOkAndHolds("some bytes"));
}

TEST_F(RefoldTest, IngestsATreeFromItsArchives) {
  std::string tree = absl::StrCat(root_, "/tree");
  std::string archive = absl::StrCat(root_, "/a.zip");
  ASSERT_THAT(bedrock::MakeDirectory(tree), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/a", "some bytes"), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/b", "others"), IsOk());
  std::vector<ZippedFile> members = {{.name = "x", .contents = "some bytes"}};
  ASSERT_THAT(
      bedrock::WriteStringToFile(archive, Zip(members, ZipProgram::kInfoZip)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(
      Result ingest,
      Refold({absl::StrCat("--archives=", archive), "ingest", tree}));
  EXPECT_EQ(ingest.status, 0);
  EXPECT_THAT(ingest.output,
              AllOf(testing::StartsWith(absl::StrCat("{\"archive\":\"", archive,
                                                     "\",\"object\":")),
                    HasSubstr("\"files\":1,\"needed\":true,\"stored\":false,"
                              "\"problems\":[],\"located\":\""),
                    HasSubstr("/a.zip\"}\n"
                              "{\"path\":\"./b\",\"size\":6,"
                              "\"loose\":\"no archive has it\"}\n{\"tree\":"),
                    HasSubstr("\"checkpoint_size\":0,"),
                    HasSubstr("\"size_from_archives\":10}")));
  ASSERT_OK_AND_ASSIGN(Result none,
                       Refold({absl::StrCat("--archives=", archive),
                               "--checkpoint_spacing=0", "ingest", tree}));
  EXPECT_NE(none.status, 0);

  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  ASSERT_OK_AND_ASSIGN(Result explain, Refold({"explain", id.Hex()}));
  EXPECT_THAT(explain.output, HasSubstr("/a.zip\"}"));
  // Moved, it is found again once it is located.
  std::string moved = absl::StrCat(root_, "/b.zip");
  ASSERT_THAT(bedrock::syscalls::renameat2(bedrock::DirFd::kCwd, archive,
                                           bedrock::DirFd::kCwd, moved, 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.status, 1);
  ASSERT_OK_AND_ASSIGN(Result locate, Refold({"--dry_run", "locate", moved}));
  EXPECT_EQ(locate.status, 0);
  ASSERT_OK_AND_ASSIGN(cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.status, 1);
  ASSERT_OK_AND_ASSIGN(locate, Refold({"locate", moved}));
  EXPECT_EQ(locate.status, 0);
  ASSERT_OK_AND_ASSIGN(cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.output, "some bytes");
}

TEST_F(RefoldTest, MaterializesATree) {
  std::string tree = absl::StrCat(root_, "/tree");
  std::string copy = absl::StrCat(root_, "/copy");
  ASSERT_THAT(bedrock::MakeDirectory(tree), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/file", "some bytes"), IsOk());
  ASSERT_OK_AND_ASSIGN(Result ingest, Refold({"ingest", tree}));
  constexpr size_t kHexSize = 64;
  std::string_view kKey = "\"manifest\":\"";
  std::string id =
      ingest.output.substr(ingest.output.find(kKey) + kKey.size(), kHexSize);

  ASSERT_OK_AND_ASSIGN(Result made,
                       Refold({"--dry_run", "materialize", id, copy}));
  EXPECT_EQ(made.status, 0);
  ASSERT_OK_AND_ASSIGN(made, Refold({"materialize", id, copy}));
  EXPECT_EQ(made.status, 0);
  EXPECT_THAT(made.output, testing::StartsWith(absl::StrCat(
                               "{\"tree\":\"", copy, "\",\"manifest\":\"", id,
                               "\",\"inodes\":2,\"size\":10,\"differences\":0,"
                               "\"not_looked_for\":[")));
  EXPECT_THAT(bedrock::ReadFileToString(copy + "/file"),
              absl_testing::IsOkAndHolds("some bytes"));

  // What is not as it was is told, and is no success.
  ASSERT_THAT(bedrock::syscalls::linkat(bedrock::DirFd::kCwd, tree + "/file",
                                        bedrock::DirFd::kCwd,
                                        absl::StrCat(root_, "/outside"), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ingest, Refold({"ingest", tree}));
  id = ingest.output.substr(ingest.output.find(kKey) + kKey.size(), kHexSize);
  ASSERT_OK_AND_ASSIGN(made, Refold({"materialize", id, copy + "2"}));
  EXPECT_EQ(made.status, 1);
  EXPECT_THAT(made.output,
              testing::StartsWith("{\"path\":\"./file\",\"differs\":\"number "
                                  "of links\"}\n{\"tree\""));
  ASSERT_OK_AND_ASSIGN(made, Refold({"materialize", id}));
  EXPECT_EQ(made.status, 2);
}

TEST_F(RefoldTest, DoesNotIngestItsStore) {
  ASSERT_OK_AND_ASSIGN(Result ingest, Refold({"ingest", root_}));
  EXPECT_EQ(ingest.status, 1);
  EXPECT_EQ(ingest.output, "");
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

  ASSERT_OK_AND_ASSIGN(verify, Refold({"verify", "no id", part_}));
  EXPECT_EQ(verify.status, 1);
  EXPECT_THAT(verify.output,
              AllOf(HasSubstr("{\"object\":\"no id\",\"ok\":false"),
                    HasSubstr(absl::StrCat("{\"object\":\"", part_, "\""))));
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
  // The build has told it which commit it is.
  ASSERT_OK_AND_ASSIGN(Result explain, Refold({"explain", id.Hex()}));
  EXPECT_THAT(explain.output, testing::ContainsRegex(
                                  "\"proved_by\":\"[0-9a-f]{40}(-changed)?\""));
  ASSERT_OK_AND_ASSIGN(Result restore, Refold({"restore", id.Hex()}));
  EXPECT_EQ(restore.status, 0);
  ASSERT_OK_AND_ASSIGN(Result verify, Refold({"verify"}));
  EXPECT_EQ(verify.status, 0);
}

TEST_F(RefoldTest, RecompressesAZipAndGivesItBack) {
  const std::string kZip = "refold/testonly/torrentzip.zip";
  ASSERT_OK_AND_ASSIGN(std::string zip, bedrock::ReadFileToString(kZip));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(zip)));
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kZip}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr(absl::StrCat("{\"zip\":\"", kZip,
                                           "\",\"ok\":true,\"object\":\"",
                                           id.Hex(), "\"")),
                    HasSubstr("\"rebuilt_members\":2,")));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_TRUE(cat.output == zip);
  // It is what was asked for.
  ASSERT_OK_AND_ASSIGN(Result gc, Refold({"--delete", "gc"}));
  EXPECT_EQ(gc.status, 0);
  EXPECT_THAT(gc.output, Not(HasSubstr(id.Hex())));
  ASSERT_OK_AND_ASSIGN(cat, Refold({"cat", id.Hex()}));
  EXPECT_TRUE(cat.output == zip);
  // A zip is known by its bytes, and not by its name.
  ASSERT_OK_AND_ASSIGN(result,
                       Refold({"recompress", "refold/testonly/text.txt"}));
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.output, HasSubstr("\"ok\":false,\"error\":"));
}

TEST_F(RefoldTest, RecompressesAVideoAndGivesItBack) {
  const std::string kVideo = "refold/testonly/high.mkv";
  ASSERT_OK_AND_ASSIGN(std::string video, bedrock::ReadFileToString(kVideo));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(video)));
  // A dry run says the same.
  for (std::string_view dry_run : {"--dry_run=false", "--dry_run=true"}) {
    ASSERT_OK_AND_ASSIGN(Result result,
                         Refold({std::string(dry_run), "recompress", kVideo}));
    EXPECT_EQ(result.status, 0);
    EXPECT_THAT(result.output,
                AllOf(HasSubstr(absl::StrCat("{\"video\":\"", kVideo,
                                             "\",\"ok\":true,\"object\":\"",
                                             id.Hex(), "\"")),
                      HasSubstr("\"videos\":1,\"video_slices\":30,")));
  }
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_TRUE(cat.output == video);
}

TEST_F(RefoldTest, SaysWhatTheHeadersOfATransportStreamTake) {
  const std::string kVideo = "refold/testonly/high.m2ts";
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kVideo}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("\"transport_streams\":1,"),
                    HasSubstr("\"transport_headers_size\":"),
                    HasSubstr("\"transport_records_size\":"),
                    HasSubstr("\"videos\":1,\"video_slices\":30,")));
}

TEST_F(RefoldTest, SaysWhatAProgramStreamHas) {
  ASSERT_OK_AND_ASSIGN(Result result,
                       Refold({"recompress", "refold/testonly/high.vob"}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("\"program_streams\":1,"),
                    HasSubstr("\"program_headers_size\":"),
                    HasSubstr("\"program_records_size\":"),
                    HasSubstr("\"videos\":1,\"video_slices\":30,")));
}

// It has none of the kinds that have a name here.
TEST_F(RefoldTest, RecompressesAFileWithDeflateInIt) {
  ASSERT_OK_AND_ASSIGN(Result result,
                       Refold({"recompress", "refold/testonly/picture.png"}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output, HasSubstr("\"file\":"));
  EXPECT_THAT(result.output, Not(HasSubstr("\"video")));
  // Nor does it get that of a file inside.
  const std::string kFile = File(
      Compressed(Zip(std::array{ZippedFile{
                         .name = "a", .contents = std::string(100'000, 'a')}},
                     ZipProgram::kInfoZip, {"-X"}) +
                     std::string(100'000, 'b'),
                 "gzip"));
  ASSERT_OK_AND_ASSIGN(result, Refold({"recompress", kFile}));
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("\"file\":"), HasSubstr("\"archives\":1")));
}

TEST_F(RefoldTest, TriesAVideoForTheDeepArchive) {
  const std::string kVideo = "refold/testonly/high.mkv";
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kVideo}));
  EXPECT_EQ(result.status, 0);
  auto stored_size = [](const Result &of) {
    return nlohmann::json::parse(of.output).at("stored_size").get<uint64_t>();
  };
  ASSERT_OK_AND_ASSIGN(
      Result deep, Refold({"--dry_run", "--mode=deep", "recompress", kVideo}));
  EXPECT_EQ(deep.status, 0);
  EXPECT_LT(stored_size(deep), stored_size(result));
  // It is not stored, as nothing would say that it is slow to read.
  ASSERT_OK_AND_ASSIGN(deep, Refold({"--mode=deep", "recompress", kVideo}));
  EXPECT_EQ(deep.status, 1);
  EXPECT_THAT(deep.output, HasSubstr("only be tried with a dry run"));
  ASSERT_OK_AND_ASSIGN(deep, Refold({"--mode=deep", "recompress",
                                     "refold/testonly/discs/full.cue"}));
  EXPECT_EQ(deep.status, 1);
  EXPECT_THAT(deep.output, HasSubstr("only be tried with a dry run"));
}

TEST_F(RefoldTest, TriesAnyFileForTheDeepArchive) {
  const std::string path = File(std::string(5'000, 'a'));
  // A dry run needs a store too.
  ASSERT_THAT(Refold({"put", path}), IsOk());
  ASSERT_OK_AND_ASSIGN(
      Result deep, Refold({"--dry_run", "--mode=deep", "recompress", path}));
  EXPECT_EQ(deep.status, 0);
  EXPECT_THAT(deep.output, HasSubstr("\"other\":"));
  EXPECT_THAT(deep.output, HasSubstr("\"size\":5000,"));
  EXPECT_THAT(deep.output, Not(HasSubstr("\"video")));
}

TEST_F(RefoldTest, RecompressesACdImageWithoutASheet) {
  const std::string kImage = "refold/testonly/track.bin";
  const std::string kRar = "refold/testonly/rar/track/track.rar";
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kImage, kRar}));
  EXPECT_EQ(result.status, 0);
  constexpr std::string_view kCounts =
      "\"cd_images\":1,\"cd_sectors\":690,\"cd_audio_sectors\":230,"
      "\"cd_whole_sectors\":1,\"unplanned_cd_images\":0,";
  size_t rar = result.output.find("{\"rar\":");
  ASSERT_NE(rar, std::string::npos) << result.output;
  EXPECT_THAT(result.output.substr(0, rar),
              AllOf(HasSubstr("{\"cd_image\":\"refold/testonly/track.bin\","),
                    HasSubstr(kCounts)));
  EXPECT_THAT(result.output.substr(rar), HasSubstr(kCounts));
}

// A fault in refold costs space and no file, and the command says so.
TEST_F(RefoldTest, StoresAsItIsWhatAFaultWouldNotGiveBack) {
  const std::string kFaulty = "refold/refold_with_a_fault";
  const std::string kDiscs = "refold/testonly/discs/";
  for (const auto &[named, file] :
       {std::pair<std::string, std::string>("refold/testonly/track.bin",
                                            "refold/testonly/track.bin"),
        {"refold/testonly/rar/track/track.rar",
         "refold/testonly/rar/track/track.rar"},
        {kDiscs + "clone.ccd", kDiscs + "clone.img"}}) {
    // A store of its own, since some have the same bytes.
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "refold"));
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(file));
    ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(bytes)));
    ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", named}, kFaulty));
    EXPECT_EQ(result.status, 1) << named;
    EXPECT_THAT(
        result.output,
        AllOf(HasSubstr("\"ok\":true"),
              HasSubstr("\"fault\":\"DATA_LOSS: It is stored as it is")));
    ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
    EXPECT_EQ(cat.status, 0);
    EXPECT_TRUE(cat.output == bytes) << named;
  }
}

// A disc is one also if there is a zip archive on it.
TEST_F(RefoldTest, RecompressesTheImageOfADataDisc) {
  std::string zip = Zip(
      std::array{ZippedFile{.name = "a", .contents = std::string(9'000, 'a')}},
      ZipProgram::kInfoZip, {"-X"});
  std::string image = root_ + "/disc.iso";
  ASSERT_THAT(
      bedrock::WriteStringToFile(
          image, Iso(std::array{IsoMember{.name = "A.ZIP", .contents = zip}})),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", image}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("{\"iso_image\":"), HasSubstr("\"archives\":1,"),
                    HasSubstr(absl::StrCat("\"iso_images\":1,\"iso_files\":1,"
                                           "\"iso_files_size\":",
                                           zip.size(), ","))));
}

// What is in an archive is said beside what the archive is.
TEST_F(RefoldTest, SaysWhatVideosAZipHas) {
  ASSERT_OK_AND_ASSIGN(std::string video,
                       bedrock::ReadFileToString("refold/testonly/high.mkv"));
  const std::string kZip = root_ + "/a.zip";
  ASSERT_THAT(
      bedrock::WriteStringToFile(
          kZip, Zip(std::array{ZippedFile{.name = "a.mkv", .contents = video}},
                    ZipProgram::kInfoZip, {"-X"})),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kZip}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("{\"zip\":"),
                    HasSubstr("\"videos\":1,\"video_slices\":30,")));
}

TEST_F(RefoldTest, RecompressesTheVolumesOfARar) {
  const std::string kRar = "refold/testonly/rar/old_names/old_names.r00";
  ASSERT_OK_AND_ASSIGN(std::string volume, bedrock::ReadFileToString(kRar));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(volume)));
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kRar}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(
      result.output,
      AllOf(HasSubstr(absl::StrCat("{\"object\":\"", id.Hex(),
                                   "\",\"name\":\"old_names.r00\",\"size\":",
                                   volume.size(), "}\n")),
            HasSubstr("\"name\":\"old_names.rar\""),
            HasSubstr(absl::StrCat("{\"rar\":\"", kRar, "\",\"ok\":true,")),
            HasSubstr("\"members\":5,")));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_TRUE(cat.output == volume);
  // Without the one between them.
  for (std::string_view name : {".rar", ".r01"}) {
    ASSERT_OK_AND_ASSIGN(volume, bedrock::ReadFileToString(absl::StrCat(
                                     kRar.substr(0, kRar.size() - 4), name)));
    ASSERT_THAT(
        bedrock::WriteStringToFile(absl::StrCat(root_, "/a", name), volume),
        IsOk());
  }
  ASSERT_OK_AND_ASSIGN(result, Refold({"recompress", root_ + "/a.rar"}));
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(result.output, HasSubstr("\"ok\":false,\"error\":"));
}

TEST_F(RefoldTest, SaysWhatTwoFormsOfAGameCubeDiscShare) {
  const std::string kDiscs = "refold/testonly/gamecube/";
  ASSERT_OK_AND_ASSIGN(Result result,
                       Refold({"recompress", kDiscs + "padded.iso",
                               kDiscs + "moved.gcz", kDiscs + "none.iso"}));
  EXPECT_EQ(result.status, 1);
  EXPECT_THAT(
      result.output,
      AllOf(HasSubstr("{\"gamecube\":\"refold/testonly/gamecube/padded.iso\","),
            HasSubstr("\"shared_size\":0,\"gamecube_discs\":1,\"gczs\":0,"),
            HasSubstr("\"gamecube_discs\":1,\"gczs\":1,"),
            HasSubstr("{\"file\":\"refold/testonly/gamecube/none.iso\","
                      "\"ok\":false,")));
  // Once for the disc, which shares nothing, and not for its GCZ.
  EXPECT_EQ(result.output.find("\"shared_size\":0,"),
            result.output.rfind("\"shared_size\":0,"));
}

TEST_F(RefoldTest, ADryRunPacksNothingAgainForTheNextFile) {
  // A dry run makes no store.
  ASSERT_THAT(Refold({"put", File("some bytes")}), IsOk());
  const std::string kDisc = "refold/testonly/gamecube/padded.iso";
  for (const std::string &file :
       {kDisc, std::string("refold/testonly/rar/old_names/old_names.r00")}) {
    SCOPED_TRACE(file);
    ASSERT_OK_AND_ASSIGN(Result result,
                         Refold({"--dry_run", "recompress", file, file}));
    EXPECT_EQ(result.status, 0);
    size_t second = result.output.find("\"packed_size\":0}");
    ASSERT_NE(second, std::string::npos) << result.output;
    // Of the first, something was packed, and all is shared by the second.
    EXPECT_LT(result.output.find("\"packed_size\":"), second);
    EXPECT_EQ(result.output.find("\"packed_size\":0}", second + 1),
              std::string::npos);
    EXPECT_EQ(result.output.rfind("\"shared_size\":0,"),
              result.output.find("\"shared_size\":0,"));
  }
}

TEST_F(RefoldTest, AFileThatIsGivenTwiceSharesAllThatIsStored) {
  ASSERT_OK_AND_ASSIGN(
      std::string gcz,
      bedrock::ReadFileToString("refold/testonly/gamecube/padded.gcz"));
  // Cut short, it is stored as it is, and has hashes.
  gcz.resize(700'000);
  const std::string kFile = root_ + "/cut.gcz";
  ASSERT_THAT(bedrock::WriteStringToFile(kFile, gcz), IsOk());
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kFile, kFile}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(
      result.output,
      AllOf(HasSubstr("\"stored_size\":700000,\"shared_size\":0,"),
            HasSubstr("\"stored_size\":700000,\"shared_size\":700000,")));
}

TEST_F(RefoldTest, SaysWhatTheSheetCallsATrack) {
  const std::string kDisc = root_ + "/disc";
  ASSERT_THAT(bedrock::syscalls::mkdir(kDisc, 0700), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kDisc + "/1.bin",
                                         std::string(100 * 2352, 'a')),
              IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kDisc + "/2.ape", "a track"), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kDisc + "/a.cue", R"(
FILE "1.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
FILE "2.wav" WAVE
TRACK 02 AUDIO
INDEX 01 00:00:00
)"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kDisc + "/a.cue"}));
  EXPECT_EQ(result.status, 0);
  EXPECT_THAT(result.output,
              AllOf(HasSubstr("\"name\":\"1.bin\",\"size\":235200}\n"),
                    HasSubstr("\"name\":\"2.ape\",\"size\":7,"
                              "\"named_as\":\"2.wav\"}\n"),
                    HasSubstr("\"missing\":[]")));
}

TEST_F(RefoldTest, RemovesOnlyWhatNothingNeeds) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File("some bytes")}));
  EXPECT_EQ(put.status, 0);
  std::string tree = absl::StrCat(root_, "/tree");
  ASSERT_THAT(bedrock::MakeDirectory(tree), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/file", "in a tree"), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId in_tree, IdOf(*InMemory("in a tree")));
  ASSERT_OK_AND_ASSIGN(Result ingest, Refold({"ingest", tree}));
  EXPECT_EQ(ingest.status, 0);

  // Nobody asked for the join. A listing removes nothing.
  const auto kIsListed =
      AllOf(HasSubstr(absl::StrCat("{\"object\":\"", part_,
                                   "\",\"needed\":false,\"size\":3}\n")),
            HasSubstr(whole_), Not(HasSubstr(id.Hex())),
            Not(HasSubstr(in_tree.Hex())));
  for (int i = 0; i < 2; ++i) {
    ASSERT_OK_AND_ASSIGN(Result gc, Refold({"gc"}));
    EXPECT_EQ(gc.status, 0);
    EXPECT_THAT(gc.output, kIsListed);
    EXPECT_THAT(gc.output,
                testing::EndsWith("{\"deleted\":false,\"size\":6}\n"));
  }
  ASSERT_OK_AND_ASSIGN(Result gc, Refold({"--dry_run", "--delete", "gc"}));
  EXPECT_THAT(gc.output, HasSubstr("\"deleted\":false"));
  ASSERT_OK_AND_ASSIGN(gc, Refold({"--delete", "gc"}));
  EXPECT_EQ(gc.status, 0);
  EXPECT_THAT(gc.output, kIsListed);
  EXPECT_THAT(gc.output, testing::EndsWith("{\"deleted\":true,\"size\":6}\n"));
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", whole_}));
  EXPECT_EQ(cat.status, 1);
  ASSERT_OK_AND_ASSIGN(cat, Refold({"cat", in_tree.Hex()}));
  EXPECT_EQ(cat.output, "in a tree");

  ASSERT_OK_AND_ASSIGN(Result forget,
                       Refold({"--dry_run", "forget", id.Hex()}));
  EXPECT_EQ(forget.status, 0);
  ASSERT_OK_AND_ASSIGN(gc, Refold({"gc"}));
  EXPECT_THAT(gc.output, Not(HasSubstr(id.Hex())));
  ASSERT_OK_AND_ASSIGN(forget, Refold({"forget", id.Hex()}));
  EXPECT_EQ(forget.status, 0);
  ASSERT_OK_AND_ASSIGN(gc, Refold({"gc"}));
  EXPECT_THAT(gc.output, HasSubstr(id.Hex()));
  ASSERT_OK_AND_ASSIGN(forget, Refold({"forget", id.Hex()}));
  EXPECT_EQ(forget.status, 1);
}

TEST_F(RefoldTest, UpgradesWhatIsStoredWhole) {
  std::string text;
  for (int i = 0; i < 5000; ++i) absl::StrAppend(&text, i * i, "\n");
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(text)));
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File(text)}));
  EXPECT_EQ(put.status, 0);

  ASSERT_OK_AND_ASSIGN(Result list, Refold({"upgrade"}));
  EXPECT_EQ(list.status, 0);
  EXPECT_THAT(list.output,
              AllOf(HasSubstr(id.Hex()), HasSubstr("{\"untried\":1,")));
  ASSERT_OK_AND_ASSIGN(Result dry, Refold({"--dry_run", "--apply", "upgrade"}));
  EXPECT_EQ(dry.status, 0);
  EXPECT_THAT(dry.output, AllOf(HasSubstr("\"candidate\":\"contents\""),
                                HasSubstr("{\"applied\":false,")));
  ASSERT_OK_AND_ASSIGN(Result undo, Refold({"undo", id.Hex()}));
  EXPECT_EQ(undo.status, 1);

  ASSERT_OK_AND_ASSIGN(Result apply, Refold({"--apply", "upgrade"}));
  EXPECT_EQ(apply.status, 0);
  EXPECT_THAT(apply.output, HasSubstr("{\"applied\":true,"));
  ASSERT_OK_AND_ASSIGN(list, Refold({"upgrade"}));
  EXPECT_EQ(list.output, "{\"untried\":0,\"stored\":0}\n");
  ASSERT_OK_AND_ASSIGN(undo, Refold({"--dry_run", "undo", id.Hex()}));
  EXPECT_EQ(undo.status, 0);
  ASSERT_OK_AND_ASSIGN(Result gc, Refold({"--delete", "gc"}));
  EXPECT_THAT(gc.output, HasSubstr(id.Hex()));
  ASSERT_OK_AND_ASSIGN(undo, Refold({"undo", id.Hex()}));
  EXPECT_EQ(undo.status, 1);
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", id.Hex()}));
  EXPECT_EQ(cat.output, text);
}

TEST_F(RefoldTest, KeepsTheModeOfAFileUntilItIsChanged) {
  std::string path = File("some bytes");
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  auto root = [&](std::string_view mode) {
    return absl::StrCat("{\"object\":\"", id.Hex(),
                        "\",\"tree\":false,\"mode\":\"", mode, "\"}\n");
  };
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"--mode=deep", "put", path}));
  EXPECT_EQ(put.status, 0);
  ASSERT_OK_AND_ASSIGN(Result roots, Refold({"roots"}));
  EXPECT_EQ(roots.output, root("deep"));
  ASSERT_OK_AND_ASSIGN(put, Refold({"put", path}));
  ASSERT_OK_AND_ASSIGN(roots, Refold({"roots"}));
  EXPECT_EQ(roots.output, root("deep"));
  // Only listed, or only tried.
  for (std::string_view flag : {"--mode=normal", "--dry_run"}) {
    ASSERT_OK_AND_ASSIGN(
        Result upgrade,
        Refold({"--mode=normal", std::string(flag), "upgrade", id.Hex()}));
    EXPECT_EQ(upgrade.status, 0);
    ASSERT_OK_AND_ASSIGN(roots, Refold({"roots"}));
    EXPECT_EQ(roots.output, root("deep"));
  }
  ASSERT_OK_AND_ASSIGN(Result upgrade, Refold({"--mode=normal", "--apply",
                                               "upgrade", id.Hex()}));
  EXPECT_EQ(upgrade.status, 0);
  ASSERT_OK_AND_ASSIGN(roots, Refold({"roots"}));
  EXPECT_EQ(roots.output, root("normal"));
  // It may be another file with the same bytes, so only an upgrade takes it to
  // the deep archive.
  for (std::string_view command : {"put", "locate"}) {
    ASSERT_OK_AND_ASSIGN(Result again,
                         Refold({"--mode=deep", std::string(command), path}));
    EXPECT_EQ(again.status, 0);
    EXPECT_THAT(again.output, HasSubstr(",\"mode\":\"normal\"}"));
    ASSERT_OK_AND_ASSIGN(roots, Refold({"roots"}));
    EXPECT_EQ(roots.output, root("normal"));
  }
}

TEST_F(RefoldTest, LocatesAFileForTheDeepArchive) {
  ASSERT_OK_AND_ASSIGN(Result locate,
                       Refold({"--mode=deep", "locate", File("some bytes")}));
  EXPECT_EQ(locate.status, 0);
  EXPECT_THAT(locate.output, HasSubstr(",\"mode\":\"deep\"}"));
  ASSERT_OK_AND_ASSIGN(Result roots, Refold({"roots"}));
  EXPECT_THAT(roots.output, HasSubstr("\"mode\":\"deep\""));
}

TEST_F(RefoldTest, IngestsATreeForTheDeepArchive) {
  std::string tree = absl::StrCat(root_, "/tree");
  ASSERT_THAT(bedrock::MakeDirectory(tree), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(tree + "/file", "some bytes"), IsOk());
  ASSERT_OK_AND_ASSIGN(Result ingest, Refold({"--mode=deep", "ingest", tree}));
  EXPECT_EQ(ingest.status, 0);
  ASSERT_OK_AND_ASSIGN(Result roots, Refold({"roots"}));
  EXPECT_THAT(roots.output, HasSubstr("\"tree\":true,\"mode\":\"deep\""));
  ASSERT_OK_AND_ASSIGN(ingest, Refold({"ingest", tree}));
  EXPECT_EQ(ingest.status, 0);
  ASSERT_OK_AND_ASSIGN(Result same, Refold({"roots"}));
  EXPECT_EQ(same.output, roots.output);
}

TEST_F(RefoldTest, RefusesToUpgradeWhatNobodyAskedFor) {
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File("some bytes")}));
  ASSERT_OK_AND_ASSIGN(ObjectId other, IdOf(*InMemory("not stored")));
  for (std::string_view flag : {"--dry_run", "--apply", "--nodry_run"}) {
    ASSERT_OK_AND_ASSIGN(Result upgrade,
                         Refold({std::string(flag), "upgrade", other.Hex()}));
    EXPECT_EQ(upgrade.status, 1);
  }
}

// Neither all roots at once by a slip, nor some of those that are named.
TEST_F(RefoldTest, ChangesTheModeOfAllThatAreNamedOrOfNone) {
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File("some bytes")}));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory("some bytes")));
  ASSERT_OK_AND_ASSIGN(ObjectId other, IdOf(*InMemory("not stored")));
  ASSERT_OK_AND_ASSIGN(Result all,
                       Refold({"--mode=deep", "--apply", "upgrade"}));
  EXPECT_EQ(all.status, 1);
  ASSERT_OK_AND_ASSIGN(Result two, Refold({"--mode=deep", "--apply", "upgrade",
                                           id.Hex(), other.Hex()}));
  EXPECT_EQ(two.status, 1);
  ASSERT_OK_AND_ASSIGN(Result roots, Refold({"roots"}));
  EXPECT_THAT(roots.output, HasSubstr("\"normal\""));
  for (const std::vector<std::string> &wrong :
       std::vector<std::vector<std::string>>{{"--mode=slow", "roots"},
                                             {"--mode=deep", "roots"},
                                             {"--mode=slow", "put", "x"}}) {
    ASSERT_OK_AND_ASSIGN(Result refused, Refold(wrong));
    EXPECT_EQ(refused.status, 2);
  }
}

// What another root needs is not tried.
TEST_F(RefoldTest, UpgradesOnlyWhatIsNamed) {
  std::vector<ObjectId> ids;
  for (int start : {0, 9000}) {
    std::string text;
    for (int i = start; i < start + 5000; ++i) {
      absl::StrAppend(&text, i * i, "\n");
    }
    ASSERT_OK_AND_ASSIGN(ids.emplace_back(), IdOf(*InMemory(text)));
    ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File(text)}));
    EXPECT_EQ(put.status, 0);
  }
  ASSERT_OK_AND_ASSIGN(Result list, Refold({"upgrade", ids[0].Hex()}));
  EXPECT_THAT(list.output,
              AllOf(HasSubstr(ids[0].Hex()), HasSubstr("{\"untried\":1,")));
  ASSERT_OK_AND_ASSIGN(Result apply,
                       Refold({"--apply", "upgrade", ids[0].Hex()}));
  EXPECT_EQ(apply.status, 0);
  ASSERT_OK_AND_ASSIGN(list, Refold({"upgrade"}));
  EXPECT_THAT(list.output,
              AllOf(HasSubstr(ids[1].Hex()), HasSubstr("{\"untried\":1,")));
}

TEST_F(RefoldTest, RemovesNothingWhileAnotherHasTheStore) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Store> store,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
    ASSERT_OK_AND_ASSIGN(Result gc, Refold({"--delete", "gc"}));
    EXPECT_EQ(gc.status, 2);
    EXPECT_EQ(gc.output, "");
  }
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", whole_}));
  EXPECT_EQ(cat.output, "abcdef");
}

TEST_F(RefoldTest, ListsTheFunctionsThatTheStoreNeeds) {
  const std::string kDisc = root_ + "/disc";
  ASSERT_THAT(bedrock::syscalls::mkdir(kDisc, 0700), IsOk());
  ASSERT_THAT(bedrock::WriteStringToFile(kDisc + "/1.bin",
                                         std::string(100 * 2352, 'a')),
              IsOk());
  ASSERT_THAT(
      bedrock::WriteStringToFile(kDisc + "/a.cue",
                                 "FILE \"1.bin\" BINARY\nTRACK 01 MODE1/2352\n"
                                 "INDEX 01 00:00:00\n"),
      IsOk());
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"recompress", kDisc + "/a.cue"}));
  EXPECT_EQ(result.status, 0);
  ASSERT_OK_AND_ASSIGN(Result functions, Refold({"functions"}));
  EXPECT_EQ(functions.status, 0);
  EXPECT_EQ(functions.output,
            "{\"function\":\"unxz\",\"version\":1,\"objects\":1,"
            "\"known\":true}\n");
}

// Not a proof, as it is about files, flags and what the program prints.
TEST_F(RefoldTest, KeepsWhatItStoresWithinTheLimitsOfTheStore) {
  // Looking makes no store.
  ASSERT_OK_AND_ASSIGN(Result limits, Refold({"limits"}));
  EXPECT_EQ(limits.status, 2);
  ASSERT_OK_AND_ASSIGN(limits, Refold({"--open=1ns", "limits"}));
  EXPECT_EQ(limits.status, 0);
  EXPECT_EQ(limits.output, "{\"open\":\"1ns\",\"play\":\"5s\",\"cores\":4}\n");
  ASSERT_OK_AND_ASSIGN(
      limits, Refold({"--dry_run", "--play=9s", "--cores=2", "limits"}));
  EXPECT_EQ(limits.output, "{\"open\":\"1ns\",\"play\":\"9s\",\"cores\":2}\n");
  ASSERT_OK_AND_ASSIGN(limits, Refold({"limits"}));
  EXPECT_EQ(limits.output, "{\"open\":\"1ns\",\"play\":\"5s\",\"cores\":4}\n");

  std::string text;
  for (int i = 0; i < 5000; ++i) absl::StrAppend(&text, i * i, "\n");
  ASSERT_OK_AND_ASSIGN(Result put, Refold({"put", File(text)}));
  EXPECT_EQ(put.status, 0);
  ASSERT_OK_AND_ASSIGN(Result upgrade, Refold({"--dry_run", "upgrade"}));
  EXPECT_THAT(upgrade.output, HasSubstr("\"applied\":false,\"saved\":0,"));
  const std::string kZip = "refold/testonly/torrentzip.zip";
  ASSERT_OK_AND_ASSIGN(Result slow, Refold({"--dry_run", "recompress", kZip}));
  ASSERT_OK_AND_ASSIGN(limits, Refold({"--open=10s", "limits"}));
  EXPECT_EQ(limits.status, 0);
  ASSERT_OK_AND_ASSIGN(upgrade, Refold({"--dry_run", "upgrade"}));
  EXPECT_THAT(upgrade.output, Not(HasSubstr("\"applied\":false,\"saved\":0,")));
  ASSERT_OK_AND_ASSIGN(Result fast, Refold({"--dry_run", "recompress", kZip}));
  EXPECT_NE(slow.output, fast.output);
}

TEST_F(RefoldTest, RefusesLimitsThatItDoesNotUnderstand) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{"--open=0", "limits"},
        {"--cores=0", "limits"}}) {
    ASSERT_OK_AND_ASSIGN(Result result, Refold(arguments));
    EXPECT_EQ(result.status, 1);
  }
  ASSERT_OK_AND_ASSIGN(Result result, Refold({"--open=9s", "roots"}));
  EXPECT_EQ(result.status, 2);

  // Written by hand.
  ASSERT_THAT(
      bedrock::WriteStringToFile(root_ + "/store/limits", "open soon\n"),
      IsOk());
  const std::string kZip = "refold/testonly/torrentzip.zip";
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{"limits"},
        {"--open=9s", "limits"},
        {"recompress", kZip},
        {"upgrade"}}) {
    ASSERT_OK_AND_ASSIGN(result, Refold(arguments));
    EXPECT_EQ(result.status, 1);
  }
  // What is stored can still be read, and all three make the file anew.
  ASSERT_OK_AND_ASSIGN(result, Refold({"cat", whole_}));
  EXPECT_EQ(result.output, "abcdef");
  ASSERT_OK_AND_ASSIGN(
      result, Refold({"--open=9s", "--play=4s", "--cores=1", "limits"}));
  EXPECT_EQ(result.status, 0);
  ASSERT_OK_AND_ASSIGN(result, Refold({"limits"}));
  EXPECT_EQ(result.output, "{\"open\":\"9s\",\"play\":\"4s\",\"cores\":1}\n");

  // As refold/benchmark_main.cc notes them. Another limit leaves them there.
  ASSERT_THAT(bedrock::WriteStringToFile(root_ + "/store/limits",
                                         "takes sound 2 0.64\n"),
              IsOk());
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{"--open=9s", "limits"}, {"limits"}}) {
    ASSERT_OK_AND_ASSIGN(result, Refold(arguments));
    EXPECT_EQ(result.output,
              "{\"open\":\"9s\",\"play\":\"5s\",\"cores\":4,"
              "\"takes\":{\"sound 2\":0.64}}\n");
  }
}

TEST_F(RefoldTest, SaysWhenItIsNotUnderstood) {
  ASSERT_NO_FATAL_FAILURE(CommitAJoin());
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{}, {"tidy"}, {"cat"}, {"gc", "all"}}) {
    ASSERT_OK_AND_ASSIGN(Result result, Refold(arguments));
    EXPECT_EQ(result.status, 2);
  }
  ASSERT_OK_AND_ASSIGN(Result cat, Refold({"cat", "abc"}));
  EXPECT_EQ(cat.status, 1);
}

}  // namespace
}  // namespace refold
