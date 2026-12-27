// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_functions.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/rar_archive.h"
#include "refold/testonly/rar3_files.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

absl::StatusOr<std::shared_ptr<const Bytes>> OpenArchive(
    std::string_view name) {
  return OpenFile(bedrock::DirFd::kCwd, TestFilePath(name));
}

absl::StatusOr<std::shared_ptr<const Bytes>> Unpack(
    std::shared_ptr<const Bytes> archive, std::string_view parameters) {
  return UnpackFunction(testing::TempDir())
      ->Open(parameters, {std::move(archive)});
}

TEST(SliceFunctionTest, IsAStretchOfItsInput) {
  std::shared_ptr<const Function> slice = SliceFunction();
  ASSERT_OK_AND_ASSIGN(
      std::shared_ptr<const Bytes> bytes,
      slice->Open(SliceParameters(2, 3), {InMemory("abcdefg")}));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("cde"));
  EXPECT_THAT(slice->Open(SliceParameters(6, 2), {InMemory("abcdefg")}),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(slice->Open("abc", {InMemory("abcdefg")}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(slice->Open(SliceParameters(0, 0), {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      slice->Open(absl::StrCat(SliceParameters(0, 0), "a"), {InMemory("")}),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(GatherFunctionTest, IsStretchesOfItsInputs) {
  std::shared_ptr<const Function> gather = GatherFunction();
  std::vector<std::shared_ptr<const Bytes>> inputs = {InMemory("abcdefg"),
                                                      InMemory("0123")};
  const std::array kParts = {GatheredPart{0, 5, 2}, GatheredPart{1, 0, 4},
                             GatheredPart{0, 1, 1}};
  std::string parameters = GatherParameters(kParts);
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                       gather->Open(parameters, inputs));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("fg0123b"));
  EXPECT_THAT(gather->Open(parameters, {inputs[0]}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(gather->Open(absl::StrCat(parameters, "a"), inputs),
              StatusIs(absl::StatusCode::kDataLoss));
  const std::array kBeyond = {GatheredPart{1, 3, 2}};
  EXPECT_THAT(gather->Open(GatherParameters(kBeyond), inputs),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ShortGatherFunctionTest, IsStretchesOfItsInputs) {
  std::shared_ptr<const Function> gather = ShortGatherFunction();
  std::vector<std::shared_ptr<const Bytes>> inputs = {InMemory("abcdefg"),
                                                      InMemory("1234")};
  const std::array kParts = {GatheredPart{0, 5, 2}, GatheredPart{1, 0, 3},
                             GatheredPart{0, 0, 3}, GatheredPart{1, 3, 1},
                             GatheredPart{0, 3, 0}, GatheredPart{0, 6, 1}};
  std::string parameters = ShortGatherParameters(kParts);
  EXPECT_EQ(parameters.size(), 3 * kParts.size());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                       gather->Open(parameters, inputs));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("fg123abc4g"));
  EXPECT_THAT(gather->Open(parameters, {inputs[0]}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(gather->Open(absl::StrCat(parameters, "a"), inputs),
              StatusIs(absl::StatusCode::kDataLoss));
  const std::array kBeyond = {GatheredPart{1, 3, 2}};
  EXPECT_THAT(gather->Open(ShortGatherParameters(kBeyond), inputs),
              StatusIs(absl::StatusCode::kOutOfRange));
  // It begins one before the first byte.
  EXPECT_THAT(gather->Open(std::string("\0\1\1", 3), inputs),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(UnrarFunctionTest, BeginsAtAMember) {
  // The second member, stored: the function takes any.
  std::vector<RarredFile> members = {{.name = "a", .contents = "first"},
                                     {.name = "b", .contents = "second"},
                                     {.name = "c", .contents = "third"}};
  std::shared_ptr<const Bytes> file = InMemory(Rar(members, 5));
  ASSERT_OK_AND_ASSIGN(RarArchive archive, ReadRarVolume(*file));
  uint64_t end = archive.header_ends.at(0);
  uint64_t member = archive.members.at(1).parts.at(0).header;
  std::shared_ptr<const Function> unrar = UnrarFunction(testing::TempDir());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                       unrar->Open(UnrarParameters(9, end, member), {file}));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("secondthi"));
  // More than there is.
  ASSERT_OK_AND_ASSIGN(bytes,
                       unrar->Open(UnrarParameters(12, end, member), {file}));
  EXPECT_THAT(ReadAll(*bytes), StatusIs(absl::StatusCode::kDataLoss));
  std::string parameters = UnrarParameters(9, end, member);
  for (const std::string &damaged :
       {std::string(), absl::StrCat(parameters, "a"),
        UnrarParameters(9, end, file->size() + 1)}) {
    EXPECT_THAT(unrar->Open(damaged, {file}),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(unrar->Open(parameters, {}),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(Unrar4FunctionTest, PassesOverMembersWithoutContents) {
  constexpr uint32_t kArchives = 8;
  for (uint32_t seed = 0; seed < kArchives; ++seed) {
    std::string volume;
    std::string contents;
    std::vector<PackedRarMember> members;
    for (const Rar3File &file : RandomRar3Files(seed)) {
      if (file.contents.empty()) continue;
      members.push_back(
          {.size = file.contents.size(),
           .is_stored = false,
           .solid = file.solid,
           .parts = {{.offset = volume.size(), .size = file.packed.size()}}});
      // Between two that may belong together.
      members.push_back(
          {.size = 0, .is_stored = false, .solid = true, .parts = {}});
      volume += file.packed;
      contents += file.contents;
    }
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                         Unrar4Function(testing::TempDir())
                             ->Open(Unrar4Parameters(contents.size(), members),
                                    {InMemory(volume)}));
    ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
    EXPECT_TRUE(made == contents) << seed;
  }
}

TEST(Unrar4FunctionTest, SurvivesAnyDamagedByteOfItsParameters) {
  std::vector<Rar3File> files = RandomRar3Files(1);
  std::string volume;
  std::string contents;
  std::vector<PackedRarMember> members;
  for (const Rar3File &file : files) {
    members.push_back(
        {.size = file.contents.size(),
         .is_stored = false,
         .solid = file.solid,
         .parts = {{.offset = volume.size(), .size = file.packed.size()}}});
    volume += file.packed;
    contents += file.contents;
  }
  members.push_back({.size = 3,
                     .is_stored = true,
                     .parts = {{.offset = volume.size(), .size = 1},
                               {.offset = volume.size() + 1, .size = 2}}});
  volume += "end";
  contents += "end";
  std::shared_ptr<const Function> unrar = Unrar4Function(testing::TempDir());
  std::string parameters = Unrar4Parameters(contents.size(), members);
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                       unrar->Open(parameters, {InMemory(volume)}));
  ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
  EXPECT_TRUE(made == contents);
  for (size_t i = 0; i < parameters.size(); ++i) {
    std::string damaged = parameters;
    damaged[i] ^= 1;
    absl::StatusOr<std::shared_ptr<const Bytes>> other =
        unrar->Open(damaged, {InMemory(volume)});
    // Any answer will do, whatever the size that it says.
    if (other.ok() && (*other)->size() >= 1000) {
      ReadText(**other, 0, 1000).IgnoreError();
    }
  }
  EXPECT_THAT(unrar->Open(parameters, {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(unrar->Open(absl::StrCat(parameters, "a"), {InMemory(volume)}),
              StatusIs(absl::StatusCode::kDataLoss));
}

struct MethodCase {
  std::string_view archive;
  std::string_view member;
};
class UnpackFunctionTest : public testing::TestWithParam<MethodCase> {};
INSTANTIATE_TEST_SUITE_P(Methods, UnpackFunctionTest,
                         testing::Values(MethodCase{"bcj2", "code.bin"},
                                         MethodCase{"copy", "noise.bin"},
                                         MethodCase{"delta", "code.bin"},
                                         MethodCase{"ppmd", "text.txt"}),
                         [](const auto &test) {
                           return std::string(test.param.archive);
                         });

TEST_P(UnpackFunctionTest, MakesABlockWithoutTheHeaderOfTheArchive) {
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  ASSERT_OK_AND_ASSIGN(
      std::string member,
      bedrock::ReadFileToString(TestFilePath(GetParam().member)));
  // What is left without the header, which lies at the end.
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> packed,
                       Slice(archive, 0, read.facts.packed_end));
  ASSERT_OK_AND_ASSIGN(
      std::shared_ptr<const Bytes> bytes,
      Unpack(packed, UnpackParameters(block, block.unpacked_size())));
  ASSERT_EQ(bytes->size(), member.size());
  EXPECT_THAT(ReadText(*bytes, member.size() - 5, 5),
              IsOkAndHolds(member.substr(member.size() - 5)));
  EXPECT_THAT(ReadText(*bytes, 1000, 5), IsOkAndHolds(member.substr(1000, 5)));
  ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*bytes));
  EXPECT_TRUE(whole == member);
}

TEST_P(UnpackFunctionTest, RefusesParametersThatAreCutOrTooLong) {
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  std::string parameters = UnpackParameters(block, block.unpacked_size());
  for (size_t size = 0; size < parameters.size(); ++size) {
    EXPECT_THAT(Unpack(archive, parameters.substr(0, size)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(Unpack(archive, absl::StrCat(parameters, "a")),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(UnpackFunctionTest, SurvivesAnyDamagedByteOfItsParameters) {
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  std::string parameters = UnpackParameters(block, block.unpacked_size());
  for (size_t i = 0; i < parameters.size(); ++i) {
    std::string damaged = parameters;
    damaged[i] ^= 1;
    absl::StatusOr<std::shared_ptr<const Bytes>> bytes =
        Unpack(archive, damaged);
    // Any answer will do, whatever the size that it says.
    if (bytes.ok() && (*bytes)->size() >= 1000) {
      ReadText(**bytes, 0, 1000).IgnoreError();
    }
  }
}

TEST(UnpackFunctionTest, RefusesCodersWithoutEnd) {
  Block block;
  constexpr size_t kCoders = 33;
  for (size_t i = 0; i < kCoders; ++i) {
    block.coders.push_back({.method = Method::kX86,
                            .props = {},
                            .unpacked_size = 1,
                            .inputs = {i}});
    block.inputs.push_back({.coder = i + 1, .offset = 0, .size = 0});
  }
  block.inputs.back().coder = std::nullopt;
  EXPECT_THAT(
      Unpack(InMemory("a"), UnpackParameters(block, block.unpacked_size())),
      StatusIs(absl::StatusCode::kDataLoss));
  block.inputs[kCoders - 2].coder = std::nullopt;
  EXPECT_THAT(
      Unpack(InMemory("a"), UnpackParameters(block, block.unpacked_size())),
      IsOk());
}

TEST(UnpackFunctionTest, MayMakeOnlyWhatLiesBeforeDamage) {
  ASSERT_OK_AND_ASSIGN(std::string archive,
                       bedrock::ReadFileToString(TestFilePath("lzma.7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*InMemory(archive)));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  // The noise, and then the text. A byte in the last tenth is changed.
  archive[block.inputs[0].offset + block.packed_size * 9 / 10] ^= 1;
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes,
                       Unpack(InMemory(archive),
                              UnpackParameters(block, block.members[0].size)));
  ASSERT_OK_AND_ASSIGN(std::string noise,
                       bedrock::ReadFileToString(TestFilePath("noise.bin")));
  ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
  EXPECT_TRUE(made == noise);
  EXPECT_THAT(Unpack(InMemory(archive),
                     UnpackParameters(block, block.unpacked_size() + 1)),
              StatusIs(absl::StatusCode::kDataLoss));
}

// An archive in an archive is read through the outer one.
TEST(UnpackFunctionTest, MakesMembersOfAnArchiveInAnArchive) {
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> outer,
                       OpenArchive("nested.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*outer));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  ASSERT_OK_AND_ASSIGN(
      std::shared_ptr<const Bytes> unpacked,
      Unpack(outer, UnpackParameters(block, block.unpacked_size())));
  int archives = 0;
  uint64_t offset = 0;
  for (const Member &member : block.members) {
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> inner,
                         Slice(unpacked, offset, member.size));
    offset += member.size;
    absl::StatusOr<Archive7z> inner_read = ReadArchive7z(*inner);
    if (!inner_read.ok()) continue;
    ++archives;
    for (const absl::StatusOr<Block> &one : inner_read->blocks) {
      ASSERT_THAT(one, IsOk());
      ASSERT_OK_AND_ASSIGN(
          std::shared_ptr<const Bytes> bytes,
          Unpack(inner, UnpackParameters(*one, one->unpacked_size())));
      EXPECT_THAT(ReadAll(*bytes), IsOk());
    }
  }
  EXPECT_EQ(archives, 2);
}

}  // namespace
}  // namespace refold
