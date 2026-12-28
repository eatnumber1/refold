// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_functions.h"

#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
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
#include "refold/checkpoints.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/rar_archive.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/own.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar3_files.h"
#include "refold/testonly/rar5_encoder.h"
#include "refold/testonly/rar5_files.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

absl::StatusOr<std::unique_ptr<const Bytes>> OpenArchive(
    std::string_view name) {
  return OpenFile(bedrock::DirFd::kCwd, TestFilePath(name));
}

absl::StatusOr<std::unique_ptr<const Bytes>> Unpack(
    const Bytes &archive, std::string_view parameters) {
  return OpenOwning(UnpackFunction(testing::TempDir()), parameters,
                    Own(View(archive)));
}

TEST(SliceFunctionTest, IsAStretchOfItsInput) {
  std::unique_ptr<const Function> slice = SliceFunction();
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(*slice, SliceParameters(2, 3), Own(InMemory("abcdefg"))));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("cde"));
  EXPECT_THAT(
      OpenOwning(*slice, SliceParameters(6, 2), Own(InMemory("abcdefg"))),
      StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(OpenOwning(*slice, "abc", Own(InMemory("abcdefg"))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*slice, SliceParameters(0, 0), {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*slice, absl::StrCat(SliceParameters(0, 0), "a"),
                         Own(InMemory(""))),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(GatherFunctionTest, IsStretchesOfItsInputs) {
  std::unique_ptr<const Function> gather = GatherFunction();
  const auto inputs = Own(InMemory("abcdefg"), InMemory("0123"));
  const std::array kParts = {GatheredPart{0, 5, 2}, GatheredPart{1, 0, 4},
                             GatheredPart{0, 1, 1}};
  std::string parameters = GatherParameters(kParts);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       gather->Open(parameters, Borrow(inputs)));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("fg0123b"));
  EXPECT_THAT(gather->Open(parameters, Borrow(std::span(inputs).first(1))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(gather->Open(absl::StrCat(parameters, "a"), Borrow(inputs)),
              StatusIs(absl::StatusCode::kDataLoss));
  const std::array kBeyond = {GatheredPart{1, 3, 2}};
  EXPECT_THAT(gather->Open(GatherParameters(kBeyond), Borrow(inputs)),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ShortGatherFunctionTest, IsStretchesOfItsInputs) {
  std::unique_ptr<const Function> gather = ShortGatherFunction();
  const auto inputs = Own(InMemory("abcdefg"), InMemory("1234"));
  const std::array kParts = {GatheredPart{0, 5, 2}, GatheredPart{1, 0, 3},
                             GatheredPart{0, 0, 3}, GatheredPart{1, 3, 1},
                             GatheredPart{0, 3, 0}, GatheredPart{0, 6, 1}};
  std::string parameters = ShortGatherParameters(kParts);
  EXPECT_EQ(parameters.size(), 3 * kParts.size());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       gather->Open(parameters, Borrow(inputs)));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("fg123abc4g"));
  EXPECT_THAT(gather->Open(parameters, Borrow(std::span(inputs).first(1))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(gather->Open(absl::StrCat(parameters, "a"), Borrow(inputs)),
              StatusIs(absl::StatusCode::kDataLoss));
  const std::array kBeyond = {GatheredPart{1, 3, 2}};
  EXPECT_THAT(gather->Open(ShortGatherParameters(kBeyond), Borrow(inputs)),
              StatusIs(absl::StatusCode::kOutOfRange));
  // It begins one before the first byte.
  EXPECT_THAT(gather->Open(std::string("\0\1\1", 3), Borrow(inputs)),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// To open an object, all of its parts are looked at. No proof: crux-llvm would
// have to follow a loop over 65,536 of them.
TEST(GatherFunctionTest, TakesALargestNumberOfParts) {
  const auto inputs = Own(InMemory("a"));
  std::vector<GatheredPart> parts(kMostGatheredParts, {.size = 1});
  const std::array<std::pair<std::unique_ptr<const Function>,
                             std::string (*)(std::span<const GatheredPart>)>,
                   2>
      gathers = {{{GatherFunction(), GatherParameters},
                  {ShortGatherFunction(), ShortGatherParameters}}};
  for (const auto &[gather, parameters] : gathers) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         gather->Open(parameters(parts), Borrow(inputs)));
    EXPECT_EQ(bytes->size(), parts.size());
  }
  parts.push_back({.size = 1});
  for (const auto &[gather, parameters] : gathers) {
    EXPECT_THAT(gather->Open(parameters(parts), Borrow(inputs)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(Unrar4FunctionTest, TakesALargestNumberOfParts) {
  std::unique_ptr<const Function> unrar = Unrar4Function(testing::TempDir());
  const PackedRarMember stored = {
      .size = 2, .is_stored = true, .parts = {{.size = 1}, {.size = 1}}};
  std::vector<PackedRarMember> members(kMostGatheredParts / 2, stored);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(*unrar, Unrar4Parameters(2 * members.size(), members),
                 Own(InMemory("a"))));
  EXPECT_THAT(ReadAll(*bytes),
              IsOkAndHolds(std::string(kMostGatheredParts, 'a')));
  // One without a part counts too, as it is looked at.
  members.push_back({.size = 0, .is_stored = true, .parts = {}});
  EXPECT_THAT(
      OpenOwning(*unrar, Unrar4Parameters(2, members), Own(InMemory("a"))),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(UnrarFunctionTest, BeginsAtAMember) {
  // The second member, stored: the function takes any.
  std::vector<RarredFile> members = {{.name = "a", .contents = "first"},
                                     {.name = "b", .contents = "second"},
                                     {.name = "c", .contents = "third"}};
  std::unique_ptr<const Bytes> file = InMemory(Rar(members, 5));
  ASSERT_OK_AND_ASSIGN(RarArchive archive, ReadRarVolume(*file));
  uint64_t end = archive.header_ends.at(0);
  uint64_t member = archive.members.at(1).parts.at(0).header;
  std::unique_ptr<const Function> unrar = UnrarFunction(testing::TempDir());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(*unrar, UnrarParameters(9, end, member), Own(View(*file))));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds("secondthi"));
  // More than there is.
  ASSERT_OK_AND_ASSIGN(
      bytes,
      OpenOwning(*unrar, UnrarParameters(12, end, member), Own(View(*file))));
  EXPECT_THAT(ReadAll(*bytes), StatusIs(absl::StatusCode::kDataLoss));
  std::string parameters = UnrarParameters(9, end, member);
  for (const std::string &damaged :
       {std::string(), absl::StrCat(parameters, "a"),
        UnrarParameters(9, end, file->size() + 1)}) {
    EXPECT_THAT(OpenOwning(*unrar, damaged, Own(View(*file))),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(OpenOwning(*unrar, parameters, {}),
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
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         OpenOwning(Unrar4Function(testing::TempDir()),
                                    Unrar4Parameters(contents.size(), members),
                                    Own(InMemory(volume))));
    ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
    EXPECT_TRUE(made == contents) << seed;
  }
}

// With codes, blocks and filters at random that rar writes seldom or never.
TEST(Unrar5FunctionTest, MakesTheSameAsLibarchive) {
  for (uint32_t seed = 0; seed < 30; ++seed) {
    FakeRar rar = {.format = 5, .solid = true};
    std::string contents;
    for (const Rar5File &file : RandomRar5Files(seed)) {
      if (file.contents.empty()) continue;
      rar.members.push_back({.name = absl::StrCat(contents.size()),
                             .contents = file.contents,
                             .packed = file.packed,
                             .method = 3,
                             .dictionary_bits = kRar5FilesDictionaryBits,
                             .solid = file.solid});
      contents += file.contents;
    }
    std::unique_ptr<const Bytes> archive = InMemory(rar.Bytes());
    ASSERT_OK_AND_ASSIGN(RarArchive read, ReadRarVolume(*archive));
    std::vector<PackedRarMember> members;
    for (const RarMember &member : read.members) {
      members.push_back({.size = member.unpacked_size,
                         .solid = member.solid,
                         .parts = {{.offset = member.parts.at(0).offset,
                                    .size = member.parts.at(0).size}}});
    }
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<const Bytes> ours,
        OpenOwning(
            Unrar5Function(testing::TempDir()),
            Unrar5Parameters(contents.size(), kRar5FilesDictionary, members),
            Own(View(*archive))));
    ASSERT_OK_AND_ASSIGN(
        std::unique_ptr<const Bytes> libarchives,
        OpenOwning(UnrarFunction(testing::TempDir()),
                   UnrarParameters(contents.size(), read.header_ends.at(0),
                                   read.members.at(0).parts.at(0).header),
                   Own(View(*archive))));
    for (const std::unique_ptr<const Bytes> *made : {&ours, &libarchives}) {
      ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(**made));
      EXPECT_TRUE(bytes == contents) << seed << (made == &ours ? " ours" : "");
    }
  }
}

// The largest that RAR 5 can say, but a small file cannot reach back so far.
TEST(Unrar5FunctionTest, TakesALargeDictionaryThatIsNotUsed) {
  std::string contents(100'000, 'a');
  Rar5Encoder encoder(1, contents.size());
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = contents});
  constexpr int kLargest = 15;
  FakeRar rar = {.format = 5,
                 .members = {{.name = "a",
                              .contents = contents,
                              .packed = encoder.End(),
                              .method = 3,
                              .dictionary_bits = kLargest}}};
  std::unique_ptr<const Bytes> archive = InMemory(rar.Bytes());
  ASSERT_OK_AND_ASSIGN(RarArchive read, ReadRarVolume(*archive));
  const RarMember &member = read.members.at(0);
  EXPECT_EQ(member.dictionary, uint64_t{4} << 30);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(
          Unrar5Function(testing::TempDir()),
          Unrar5Parameters(contents.size(), member.dictionary,
                           std::array{PackedRarMember{
                               .size = contents.size(),
                               .parts = {{.offset = member.parts.at(0).offset,
                                          .size = member.parts.at(0).size}}}}),
          Own(View(*archive))));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(contents));
}

TEST(Unrar5FunctionTest, RefusesADictionaryThatIsTooLarge) {
  std::unique_ptr<const Function> unrar = Unrar5Function(testing::TempDir());
  constexpr uint64_t kSize = uint64_t{1} << 40;
  EXPECT_THAT(
      OpenOwning(*unrar, Unrar5Parameters(kSize, uint64_t{1} << 30, {}), {}),
      IsOk());
  EXPECT_THAT(
      OpenOwning(*unrar, Unrar5Parameters(kSize, (uint64_t{1} << 30) + 1, {}),
                 {}),
      StatusIs(absl::StatusCode::kDataLoss));
}

// What members of all kinds unpack to, and their volume.
struct PackedFiles {
  std::string contents;
  std::string parameters;
  std::string volume;
  bool is_rar5 = false;
};
// The files of RandomRar3Files or RandomRar5Files, and stored ones.
template <typename File>
PackedFiles Mixed(const std::vector<File> &packed_files, uint32_t seed,
                  std::vector<PackedRarMember> &members) {
  PackedFiles files;
  std::mt19937 random(seed);
  auto add = [&](const std::string &contents, const std::string &packed,
                 bool is_stored, bool solid) {
    // In two parts, as if they lay in two volumes.
    size_t half = packed.size() / 2;
    members.push_back({.size = contents.size(),
                       .is_stored = is_stored,
                       .solid = solid,
                       .parts = {{.offset = files.volume.size(), .size = half},
                                 {.offset = files.volume.size() + half,
                                  .size = packed.size() - half}}});
    files.volume += packed;
    files.contents += contents;
  };
  for (const File &file : packed_files) {
    std::string stored(random() % 30'000, '\0');
    for (char &c : stored) c = static_cast<char>(random());
    if (random() % 2 == 0) add(stored, stored, true, random() % 2 == 0);
    if (!file.contents.empty()) {
      add(file.contents, file.packed, false, file.solid);
    }
  }
  return files;
}

PackedFiles MixedRar4Files(uint32_t seed) {
  std::vector<PackedRarMember> members;
  PackedFiles files = Mixed(RandomRar3Files(seed), seed, members);
  files.parameters = Unrar4Parameters(files.contents.size(), members);
  return files;
}

PackedFiles MixedRar5Files(uint32_t seed) {
  std::vector<PackedRarMember> members;
  PackedFiles files = Mixed(RandomRar5Files(seed), seed, members);
  files.parameters =
      Unrar5Parameters(files.contents.size(), kRar5FilesDictionary, members);
  files.is_rar5 = true;
  return files;
}

absl::StatusOr<std::unique_ptr<const Bytes>> WithCheckpoints(
    const PackedFiles &files, const CheckpointSpacing &spacing,
    std::vector<uint64_t> &parts) {
  std::unique_ptr<const Bytes> volume = InMemory(files.volume);
  const std::array<const Bytes *absl_nonnull, 1> volumes = {volume.get()};
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  ASSIGN_OR_RETURN(
      parts,
      files.is_rar5
          ? WriteUnrar5Checkpoints(files.parameters, volumes, spacing, file)
          : WriteUnrar4Checkpoints(files.parameters, volumes, spacing, file));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> checkpoints,
                   BytesOfFile(std::move(file)));
  std::unique_ptr<const Function> unrar =
      files.is_rar5 ? CheckpointedUnrar5Function(testing::TempDir())
                    : CheckpointedUnrar4Function(testing::TempDir());
  return OpenOwning(std::move(unrar), files.parameters,
                    Own(std::move(volume), std::move(checkpoints)));
}

class CheckpointedUnrarTest
    : public testing::TestWithParam<std::tuple<uint32_t, bool>> {};
INSTANTIATE_TEST_SUITE_P(Seeds, CheckpointedUnrarTest,
                         testing::Combine(testing::Range(uint32_t{0},
                                                         uint32_t{30}),
                                          testing::Bool()));

TEST_P(CheckpointedUnrarTest, EachStretchIsMadeWithoutThoseBeforeIt) {
  auto [seed, is_rar5] = GetParam();
  PackedFiles files = is_rar5 ? MixedRar5Files(seed) : MixedRar4Files(seed);
  uint64_t size = files.contents.size();
  // Not a multiple of anything, and one that is.
  for (uint64_t spacing : {size / 40 + 1'009, uint64_t{65'536}}) {
    std::vector<uint64_t> parts;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                         WithCheckpoints(files, {.bytes = spacing}, parts));
    uint64_t count = (size - 1) / spacing;
    EXPECT_THAT(parts, SizeIs(count + 1));
    ASSERT_EQ(stream->size(), size);
    // The last first, so that none goes on from another.
    for (uint64_t i = count + 1; i-- != 0;) {
      ASSERT_OK_AND_ASSIGN(
          std::string stretch,
          ReadText(*stream, i * spacing,
                   static_cast<size_t>(std::min(spacing, size - i * spacing))));
      EXPECT_TRUE(stretch == files.contents.substr(i * spacing, spacing))
          << "from the checkpoint at " << i * spacing;
    }
  }
}

// A model has 1 MiB and more, which is not worth it where it is not used again.
TEST(CheckpointedUnrar4FunctionTest, AModelIsSavedOnlyIfItIsUsed) {
  for (bool is_used : {false, true}) {
    std::mt19937 random(1);
    Rar3Encoder encoder(1);
    encoder.Begin(/*solid=*/false);
    PackedFiles files;
    for (int i = 0; i < 3; ++i) {
      std::string part(100'000, ' ');
      for (char &c : part) c = static_cast<char>('a' + random() % 26);
      encoder.Add({.contents = part,
                   .ppmd = i == 0 || (i == 2 && is_used),
                   .keep_model = true});
      files.contents += part;
    }
    files.volume = encoder.End();
    files.parameters = Unrar4Parameters(
        files.contents.size(),
        std::array{PackedRarMember{
            .size = files.contents.size(),
            .parts = {{.offset = 0, .size = files.volume.size()}}}});
    std::vector<uint64_t> parts;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                         WithCheckpoints(files, {.bytes = 150'000}, parts));
    ASSERT_THAT(parts, SizeIs(2));
    // It has the 50,000 bytes behind it at most.
    EXPECT_EQ(parts[0] > 300'000, is_used) << parts[0];
    EXPECT_THAT(ReadText(*stream, 150'000, 150'000),
                IsOkAndHolds(files.contents.substr(150'000)));
  }
}

std::string Letters(size_t size, uint32_t seed) {
  std::mt19937 random(seed);
  std::string letters(size, ' ');
  for (char &c : letters) c = static_cast<char>('a' + random() % 26);
  return letters;
}

// The model lives on from file to file, and each ends its block.
TEST(CheckpointedUnrar4FunctionTest, WaitsForTheModelOfSmallFiles) {
  Rar3Encoder encoder(1);
  PackedFiles files;
  std::vector<PackedRarMember> members;
  const std::string text = Letters(3'000'000, 1);
  constexpr size_t kEach = 20'000;
  for (size_t i = 0; i < text.size(); i += kEach) {
    encoder.Begin(/*solid=*/i > 0);
    encoder.Add({.contents = std::string_view(text).substr(i, kEach),
                 .ppmd = true,
                 .keep_model = true});
    std::string packed = encoder.End();
    members.push_back(
        {.size = kEach,
         .solid = i > 0,
         .parts = {{.offset = files.volume.size(), .size = packed.size()}}});
    files.volume += packed;
    files.contents += text.substr(i, kEach);
    // Some are stored, which has nothing to do with the model.
    if (members.size() % 10 != 0) continue;
    std::string stored = Letters(1'000, 2);
    members.push_back(
        {.size = stored.size(),
         .is_stored = true,
         .parts = {{.offset = files.volume.size(), .size = stored.size()}}});
    files.volume += stored;
    files.contents += stored;
  }
  files.parameters = Unrar4Parameters(files.contents.size(), members);
  std::vector<uint64_t> parts;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                       WithCheckpoints(files, {.seconds = 0.05}, parts));
  EXPECT_GT(parts.size(), 2);
  EXPECT_LT(*std::ranges::max_element(parts), 100'000);
  ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*stream));
  EXPECT_TRUE(made == files.contents);
}

// A packed member of `size` bytes, and a stored one that has a checkpoint.
PackedFiles WithStoredBehind(std::string contents, const std::string &packed) {
  std::string stored = Letters(200'000, 9);
  PackedFiles files = {.contents = contents + stored,
                       .parameters = {},
                       .volume = packed + stored};
  files.parameters = Unrar4Parameters(
      files.contents.size(),
      std::array{
          PackedRarMember{.size = contents.size(),
                          .parts = {{.offset = 0, .size = packed.size()}}},
          PackedRarMember{
              .size = stored.size(),
              .is_stored = true,
              .parts = {{.offset = packed.size(), .size = stored.size()}}}});
  return files;
}

// Once its bytes are out, a member is read on for the next one only.
TEST(CheckpointedUnrar4FunctionTest, KeepsNothingOfAMemberThatIsTooLong) {
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  std::string text;
  for (uint32_t i = 0; i < 4; ++i) {
    std::string part = Letters(100'000, i);
    encoder.Add({.contents = part, .filter = Rar3Filter::kDelta});
    text += part;
  }
  PackedFiles files = WithStoredBehind(text.substr(0, 130'000), encoder.End());
  std::vector<uint64_t> parts;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                       WithCheckpoints(files, {.bytes = 200'000}, parts));
  ASSERT_THAT(parts, SizeIs(2));
  // Not the 70,000 bytes that its last filter made and nobody read.
  EXPECT_LT(parts[0], 10'000);
  EXPECT_THAT(ReadText(*stream, 200'000, 100'000),
              IsOkAndHolds(files.contents.substr(200'000, 100'000)));
}

TEST(CheckpointedUnrar4FunctionTest, TakesAMemberWithDamageBehindItsEnd) {
  std::string first = Letters(150'000, 1);
  std::string second = Letters(100'000, 2);
  int good = 0;
  for (uint32_t seed = 0; seed < 6; ++seed) {
    Rar3Encoder encoder(seed);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = first});
    encoder.Add({.contents = second, .filter = Rar3Filter::kDelta, .lead = 10});
    const std::string packed = encoder.End();
    std::mt19937 random(seed);
    for (int i = 0; i < 60; ++i) {
      std::string damaged = packed;
      size_t at = packed.size() * 6 / 10 - 3000 + random() % 6000;
      for (size_t j = 0; j < 40; ++j) {
        damaged[at + j] = static_cast<char>(random());
      }
      PackedFiles files = WithStoredBehind(first, damaged);
      ASSERT_OK_AND_ASSIGN(
          std::unique_ptr<const Bytes> bytes,
          OpenOwning(Unrar4Function(testing::TempDir()), files.parameters,
                     Own(InMemory(files.volume))));
      absl::StatusOr<std::string> made = ReadAll(*bytes);
      if (!made.ok() || *made != files.contents) continue;
      ++good;
      std::vector<uint64_t> parts;
      ASSERT_OK_AND_ASSIGN(bytes,
                           WithCheckpoints(files, {.bytes = 200'000}, parts));
      ASSERT_OK_AND_ASSIGN(*made, ReadAll(*bytes));
      EXPECT_TRUE(*made == files.contents) << seed << " " << i;
    }
  }
  EXPECT_GT(good, 50);
}

TEST(CheckpointedUnrar4FunctionTest,
     TakesAMemberWithAnUnknownFilterBehindItsEnd) {
  const std::string contents = Letters(10'000, 1);
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = contents});
  encoder.Add(
      {.contents = Letters(5'000, 2),
       .calls = {
           {.number = 1, .length = 100, .program = "not one of rar's own"}}});
  PackedFiles files = WithStoredBehind(contents, encoder.End());
  std::vector<uint64_t> parts;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                       WithCheckpoints(files, {.bytes = 10'000}, parts));
  EXPECT_THAT(ReadAll(*stream), IsOkAndHolds(files.contents));
}

// Of a member that is whole there can be a checkpoint, too, where its decoder
// has found the damage already.
TEST(CheckpointedUnrar5FunctionTest, TakesAMemberWithDamageBehindItsEnd) {
  constexpr size_t kStep = 65'536;
  for (bool is_short : {false, true}) {
    // The decoder unpacks this much at a time.
    size_t size = is_short ? kStep : kStep + 30'000;
    std::string contents = Letters(size, 1);
    Rar5Encoder encoder(1, size);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = contents});
    std::string packed = encoder.End();
    // Either the last symbol goes on behind the block, or the block is not the
    // last.
    char change =
        is_short ? static_cast<char>(packed[2] ^ (packed[2] - 1)) : '\x40';
    size_t place = is_short ? 2 : 0;
    packed[place] = static_cast<char>(packed[place] ^ change);
    packed[1] = static_cast<char>(packed[1] ^ change);
    std::string stored = Letters(1'000, 2);
    PackedFiles files = {.contents = contents + stored,
                         .parameters = {},
                         .volume = packed + stored,
                         .is_rar5 = true};
    files.parameters = Unrar5Parameters(
        files.contents.size(), size,
        std::array{
            PackedRarMember{.size = size, .parts = {{.size = packed.size()}}},
            PackedRarMember{
                .size = stored.size(),
                .is_stored = true,
                .parts = {{.offset = packed.size(), .size = stored.size()}}}});
    uint64_t spacing = is_short ? kStep : kStep + 10'000;
    std::vector<uint64_t> parts;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> stream,
                         WithCheckpoints(files, {.bytes = spacing}, parts));
    ASSERT_THAT(parts, SizeIs(2));
    EXPECT_THAT(ReadText(*stream, spacing,
                         static_cast<size_t>(files.contents.size() - spacing)),
                IsOkAndHolds(files.contents.substr(spacing)))
        << is_short;
  }
}

TEST(CheckpointedUnrar4FunctionTest, RefusesWhatIsNoCheckpoint) {
  PackedFiles files = MixedRar4Files(1);
  std::unique_ptr<const Function> unrar =
      CheckpointedUnrar4Function(testing::TempDir());
  std::unique_ptr<const Bytes> volume = InMemory(files.volume);
  EXPECT_THAT(OpenOwning(*unrar, files.parameters, {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*unrar, files.parameters, Own(View(*volume))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*unrar, files.parameters,
                         Own(View(*volume), InMemory("short"))),
              StatusIs(absl::StatusCode::kDataLoss));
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
  std::unique_ptr<const Function> unrar = Unrar4Function(testing::TempDir());
  std::string parameters = Unrar4Parameters(contents.size(), members);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenOwning(*unrar, parameters, Own(InMemory(volume))));
  ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
  EXPECT_TRUE(made == contents);
  for (size_t i = 0; i < parameters.size(); ++i) {
    std::string damaged = parameters;
    damaged[i] ^= 1;
    absl::StatusOr<std::unique_ptr<const Bytes>> other =
        OpenOwning(*unrar, damaged, Own(InMemory(volume)));
    // Its size may be any.
    if (other.ok() && (*other)->size() >= 1000) {
      EXPECT_THAT(ReadText(**other, 0, 1000).status(), IsOkOrDamage());
    }
  }
  EXPECT_THAT(OpenOwning(*unrar, parameters, {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      OpenOwning(*unrar, absl::StrCat(parameters, "a"), Own(InMemory(volume))),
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  ASSERT_OK_AND_ASSIGN(
      std::string member,
      bedrock::ReadFileToString(TestFilePath(GetParam().member)));
  // What is left without the header, which lies at the end.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       Slice(*archive, 0, read.facts.packed_end));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      Unpack(*packed, UnpackParameters(block, block.unpacked_size())));
  ASSERT_EQ(bytes->size(), member.size());
  EXPECT_THAT(ReadText(*bytes, member.size() - 5, 5),
              IsOkAndHolds(member.substr(member.size() - 5)));
  EXPECT_THAT(ReadText(*bytes, 1000, 5), IsOkAndHolds(member.substr(1000, 5)));
  ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*bytes));
  EXPECT_TRUE(whole == member);
}

TEST_P(UnpackFunctionTest, RefusesParametersThatAreCutOrTooLong) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  std::string parameters = UnpackParameters(block, block.unpacked_size());
  for (size_t size = 0; size < parameters.size(); ++size) {
    EXPECT_THAT(Unpack(*archive, parameters.substr(0, size)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(Unpack(*archive, absl::StrCat(parameters, "a")),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(UnpackFunctionTest, SurvivesAnyDamagedByteOfItsParameters) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> archive,
                       OpenArchive(absl::StrCat(GetParam().archive, ".7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*archive));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  std::string parameters = UnpackParameters(block, block.unpacked_size());
  for (size_t i = 0; i < parameters.size(); ++i) {
    std::string damaged = parameters;
    damaged[i] ^= 1;
    absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
        Unpack(*archive, damaged);
    // Its size may be any.
    if (bytes.ok() && (*bytes)->size() >= 1000) {
      EXPECT_THAT(ReadText(**bytes, 0, 1000).status(), IsOkOrDamage());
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
      Unpack(*InMemory("a"), UnpackParameters(block, block.unpacked_size())),
      StatusIs(absl::StatusCode::kDataLoss));
  block.inputs[kCoders - 2].coder = std::nullopt;
  EXPECT_THAT(
      Unpack(*InMemory("a"), UnpackParameters(block, block.unpacked_size())),
      IsOk());
}

TEST(UnpackFunctionTest, MayMakeOnlyWhatLiesBeforeDamage) {
  ASSERT_OK_AND_ASSIGN(std::string archive,
                       bedrock::ReadFileToString(TestFilePath("lzma.7z")));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*InMemory(archive)));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  // The noise, and then the text. A byte in the last tenth is changed.
  archive[block.inputs[0].offset + block.packed_size * 9 / 10] ^= 1;
  std::unique_ptr<const Bytes> damaged = InMemory(archive);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      Unpack(*damaged, UnpackParameters(block, block.members[0].size)));
  ASSERT_OK_AND_ASSIGN(std::string noise,
                       bedrock::ReadFileToString(TestFilePath("noise.bin")));
  ASSERT_OK_AND_ASSIGN(std::string made, ReadAll(*bytes));
  EXPECT_TRUE(made == noise);
  EXPECT_THAT(
      Unpack(*damaged, UnpackParameters(block, block.unpacked_size() + 1)),
      StatusIs(absl::StatusCode::kDataLoss));
}

// An archive in an archive is read through the outer one.
TEST(UnpackFunctionTest, MakesMembersOfAnArchiveInAnArchive) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> outer,
                       OpenArchive("nested.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z read, ReadArchive7z(*outer));
  ASSERT_OK_AND_ASSIGN(Block block, read.blocks[0]);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> unpacked,
      Unpack(*outer, UnpackParameters(block, block.unpacked_size())));
  int archives = 0;
  uint64_t offset = 0;
  for (const Member &member : block.members) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> inner,
                         Slice(*unpacked, offset, member.size));
    offset += member.size;
    absl::StatusOr<Archive7z> inner_read = ReadArchive7z(*inner);
    if (!inner_read.ok()) {
      EXPECT_THAT(inner_read, StatusIs(absl::StatusCode::kInvalidArgument));
      continue;
    }
    ++archives;
    for (const absl::StatusOr<Block> &one : inner_read->blocks) {
      ASSERT_THAT(one, IsOk());
      ASSERT_OK_AND_ASSIGN(
          std::unique_ptr<const Bytes> bytes,
          Unpack(*inner, UnpackParameters(*one, one->unpacked_size())));
      EXPECT_THAT(ReadAll(*bytes), IsOk());
    }
  }
  EXPECT_EQ(archives, 2);
}

}  // namespace
}  // namespace refold
