// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar_archive.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_rar.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

absl::StatusOr<std::vector<bedrock::FileDescriptor>> Open(
    const std::vector<std::string> &files) {
  std::vector<bedrock::FileDescriptor> opened;
  for (const std::string &bytes : files) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     OpenBytes(bytes, ::testing::TempDir()));
    opened.push_back(std::move(file));
  }
  return opened;
}

std::vector<const bedrock::FileDescriptor *> Pointers(
    const std::vector<bedrock::FileDescriptor> &files) {
  std::vector<const bedrock::FileDescriptor *> pointers;
  for (const bedrock::FileDescriptor &file : files) pointers.push_back(&file);
  return pointers;
}

absl::StatusOr<RarArchive> Read(const std::vector<std::string> &files) {
  ASSIGN_OR_RETURN(std::vector<bedrock::FileDescriptor> opened, Open(files));
  return ReadRarArchive(Pointers(opened));
}

// Both formats.
class RarArchiveTest : public ::testing::TestWithParam<int> {};
INSTANTIATE_TEST_SUITE_P(Formats, RarArchiveTest, ::testing::Values(4, 5));

TEST_P(RarArchiveTest, ReadsWhatTheHeadersSay) {
  std::vector<RarredFile> members = {
      {.name = "stored.jpg", .contents = "123456789"},
      {.name = "first", .contents = std::string(2'000'000, 'a')},
      {.name = "second", .contents = std::string(2'000'000, 'b')},
      {.name = "empty"},
      {.name = "directory/"}};
  std::string_view dictionary = GetParam() == 5 ? "-md1m" : "-md512k";
  ASSERT_OK_AND_ASSIGN(RarArchive archive,
                       Read({Rar(members, GetParam(),
                                 {"-m5", "-msjpg", "-s", "-rr", "-k",
                                  std::string(dictionary)})}));
  EXPECT_EQ(archive.format, GetParam());
  EXPECT_FALSE(archive.is_volume);
  EXPECT_FALSE(archive.more_volumes);
  EXPECT_TRUE(archive.solid);
  EXPECT_TRUE(archive.locked);
  EXPECT_TRUE(archive.has_recovery_record);
  EXPECT_EQ(archive.facts.files, 5);
  EXPECT_EQ(archive.facts.directories, 1);
  EXPECT_EQ(archive.facts.empty_files, 1);
  EXPECT_EQ(archive.facts.unsafe_names, 0);
  EXPECT_EQ(archive.facts.duplicate_names, 0);
  EXPECT_EQ(archive.facts.with_attributes, 5);
  ASSERT_THAT(archive.members, SizeIs(5));
  EXPECT_TRUE(archive.members[4].directory);
  const RarMember &stored = archive.members[0];
  EXPECT_EQ(stored.packed_size, 9);
  EXPECT_EQ(stored.unpacked_size, 9);
  EXPECT_EQ(stored.crc32, 0xCBF43926);
  EXPECT_EQ(stored.name, "stored.jpg");
  EXPECT_EQ(stored.method, 0);
  EXPECT_FALSE(stored.solid);
  EXPECT_FALSE(stored.encrypted);
  const RarMember &packed = archive.members[2];
  EXPECT_GT(packed.packed_size, 0);
  EXPECT_LT(packed.packed_size, 10'000);
  EXPECT_EQ(packed.unpacked_size, 2'000'000);
  // The empty file is packed too.
  EXPECT_EQ(archive.packed_bytes, 9 + archive.members[1].packed_size +
                                      packed.packed_size +
                                      archive.members[3].packed_size);
  EXPECT_EQ(packed.method, 5);
  EXPECT_EQ(packed.version, GetParam() == 5 ? 50 : 29);
  EXPECT_EQ(packed.dictionary, (GetParam() == 5 ? 1024 : 512) * 1024);
  EXPECT_TRUE(packed.solid);
  EXPECT_FALSE(packed.encrypted);
}

TEST_P(RarArchiveTest, KnowsAnEncryptedMember) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = "a"},
      {.name = "b", .contents = "b", .switches = {"-psecret"}}};
  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read({Rar(members, GetParam())}));
  ASSERT_THAT(archive.members, SizeIs(2));
  EXPECT_FALSE(archive.members[0].encrypted);
  EXPECT_TRUE(archive.members[1].encrypted);
}

// rar writes these only when it is told to rename members or to leave out their
// directories, which real_rar does not do.
TEST_P(RarArchiveTest, CountsBadNames) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "../up", .contents = "1"},
                             {.name = "../up", .contents = "2"}}};
  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read({rar.Bytes()}));
  EXPECT_EQ(archive.facts.unsafe_names, 2);
  EXPECT_EQ(archive.facts.duplicate_names, 1);
  EXPECT_EQ(archive.members[0].name, "../up");
}

// Rar 6.20 does not write RAR 7.
TEST(RarVersion7Test, HasDictionariesBetweenThePowersOfTwo) {
  FakeRar rar = {.members = {{.name = "a",
                              .contents = "a",
                              .method = 3,
                              .version = 70,
                              // 128 KiB times 2^16, and 3/32 of that.
                              .dictionary_bits = 16 | 3 << 5}}};
  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read({rar.Bytes()}));
  EXPECT_EQ(archive.members[0].version, 70);
  EXPECT_EQ(archive.members[0].dictionary,
            (uint64_t{8} << 30) + (uint64_t{768} << 20));
}

TEST_P(RarArchiveTest, JoinsTheVolumes) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(2'500, 'a')},
      {.name = "b", .contents = "bbb"},
      {.name = "c", .contents = "123456789"}};
  std::vector<std::string> files = RarVolumes(members, GetParam(), 1'000);
  ASSERT_THAT(files, SizeIs(3));
  ASSERT_OK_AND_ASSIGN(RarArchive first, Read({files[0]}));
  EXPECT_TRUE(first.is_volume);
  EXPECT_TRUE(first.is_first_volume);
  EXPECT_TRUE(first.more_volumes);
  ASSERT_OK_AND_ASSIGN(RarArchive last, Read({files[2]}));
  EXPECT_FALSE(last.is_first_volume);
  EXPECT_FALSE(last.more_volumes);
  EXPECT_EQ(last.volume_number, 2);
  // It has a part of the first member too, which was counted before.
  EXPECT_THAT(last.members, SizeIs(3));
  EXPECT_EQ(last.facts.files, 2);

  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read(files));
  EXPECT_FALSE(archive.more_volumes);
  EXPECT_EQ(archive.facts.files, 3);
  EXPECT_EQ(archive.packed_bytes, 2'512);
  ASSERT_THAT(archive.members, SizeIs(3));
  EXPECT_EQ(archive.members[0].packed_size, 2'500);
  EXPECT_EQ(archive.members[0].unpacked_size, 2'500);
  EXPECT_FALSE(archive.members[0].split_after);
  EXPECT_EQ(archive.members[2].crc32, 0xCBF43926);
}

TEST_P(RarArchiveTest, RefusesVolumesThatDoNotFollow) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(3'000, 'a')}};
  std::vector<std::string> files = RarVolumes(members, GetParam(), 1'000);
  ASSERT_THAT(files, SizeIs(4));
  EXPECT_THAT(Read({files[0], files[2]}).status(),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Read({files[1], files[0]}).status(),
              StatusIs(absl::StatusCode::kDataLoss));
  // Nothing follows an archive that is whole.
  EXPECT_THAT(Read({Rar(members, GetParam()), files[1]}).status(),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(RarArchiveTest, OrdersTheVolumes) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(3'000, 'a')}};
  std::vector<std::string> files = RarVolumes(members, GetParam(), 1'000);
  ASSERT_THAT(files, SizeIs(4));
  ASSERT_OK_AND_ASSIGN(std::vector<bedrock::FileDescriptor> opened,
                       Open({files[2], files[0], files[3], files[1]}));
  std::vector<const bedrock::FileDescriptor *> volumes = Pointers(opened);
  ASSERT_THAT(OrderRarVolumes(volumes), IsOk());
  EXPECT_THAT(volumes, ::testing::ElementsAre(&opened[1], &opened[3],
                                              &opened[0], &opened[2]));
}

TEST_P(RarArchiveTest, SaysWhyItCannotRead) {
  std::vector<RarredFile> members = {{.name = "a", .contents = "aaa"}};
  EXPECT_THAT(Read({Rar(members, GetParam(), {"-hpsecret"})}).status(),
              StatusIs(absl::StatusCode::kPermissionDenied));
  EXPECT_THAT(Read({"no archive"}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// No program writes so many.
TEST(RarVersion4Test, HasALimitOfBlocks) {
  std::string bytes = FakeRar{.format = 4}.Bytes();
  // Seven bytes each, which nothing is known of.
  constexpr std::string_view kBlock("\0\0\x77\0\0\x07\0", 7);
  bytes.resize(bytes.size() - kBlock.size());
  for (int i = 0; i < 4'000'000; ++i) bytes += kBlock;
  EXPECT_THAT(Read({bytes}).status(),
              StatusIs(absl::StatusCode::kUnimplemented));
}

// rar ends no volume of RAR 5 exactly where a member ends.
TEST_P(RarArchiveTest, SaysWhereUnpackingCanBegin) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = std::string(15, 'a')},
                             {.name = "b", .contents = std::string(15, 'b')},
                             {.name = "c", .contents = "c"}}};
  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read(rar.Volumes(10)));
  ASSERT_THAT(archive.runs, SizeIs(2));
  EXPECT_EQ(archive.runs[1].volume, 3);
  EXPECT_EQ(archive.runs[1].member, 2);
  rar.members[2].solid = true;
  ASSERT_OK_AND_ASSIGN(RarArchive solid, Read(rar.Volumes(10)));
  EXPECT_THAT(solid.runs, SizeIs(1));
}

TEST_P(RarArchiveTest, NoPrefixIsReadBeyondItsEnd) {
  std::vector<RarredFile> members = {{.name = "a", .contents = "aaa"}};
  std::string bytes = Rar(members, GetParam());
  size_t signature = GetParam() == 5 ? 8 : 7;
  for (size_t size = 0; size < bytes.size(); ++size) {
    absl::Status status = Read({bytes.substr(0, size)}).status();
    // RAR 4 needs no end, so one that is cut between two blocks is whole.
    if (size < signature) {
      EXPECT_THAT(status, StatusIs(absl::StatusCode::kInvalidArgument));
    } else if (GetParam() == 5) {
      EXPECT_THAT(status, StatusIs(absl::StatusCode::kDataLoss)) << size;
    }
  }
}

}  // namespace
}  // namespace refold
