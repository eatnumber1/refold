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
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "directory", .directory = true},
                             {.name = "directory/empty"},
                             {.name = "../up", .contents = "123456789"},
                             {.name = "../up",
                              .contents = std::string(700, 'a'),
                              .method = 5,
                              .dictionary_bits = 3,
                              .solid = true,
                              .encrypted = true}},
                 .solid = true,
                 .recovery_record = true,
                 .locked = true};
  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read({rar.Bytes()}));
  EXPECT_EQ(archive.format, GetParam());
  EXPECT_FALSE(archive.is_volume);
  EXPECT_FALSE(archive.more_volumes);
  EXPECT_TRUE(archive.solid);
  EXPECT_TRUE(archive.locked);
  EXPECT_TRUE(archive.has_recovery_record);
  EXPECT_EQ(archive.packed_bytes, 709);
  EXPECT_EQ(archive.facts.files, 4);
  EXPECT_EQ(archive.facts.directories, 1);
  EXPECT_EQ(archive.facts.empty_files, 1);
  EXPECT_EQ(archive.facts.unsafe_names, 2);
  EXPECT_EQ(archive.facts.duplicate_names, 1);
  EXPECT_EQ(archive.facts.with_attributes, 4);
  ASSERT_THAT(archive.members, SizeIs(4));
  EXPECT_TRUE(archive.members[0].directory);
  const RarMember &stored = archive.members[2];
  EXPECT_EQ(stored.packed_size, 9);
  EXPECT_EQ(stored.unpacked_size, 9);
  EXPECT_EQ(stored.crc32, 0xCBF43926);
  EXPECT_EQ(stored.name_end, "./up");
  EXPECT_EQ(stored.method, 0);
  EXPECT_FALSE(stored.solid);
  EXPECT_FALSE(stored.encrypted);
  const RarMember &packed = archive.members[3];
  EXPECT_EQ(packed.method, 5);
  EXPECT_EQ(packed.version, GetParam() == 5 ? 50 : 29);
  EXPECT_EQ(packed.dictionary, (GetParam() == 5 ? 1024 : 512) * 1024);
  EXPECT_TRUE(packed.solid);
  EXPECT_TRUE(packed.encrypted);
}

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
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = std::string(25, 'a')},
                             {.name = "b", .contents = "bbb"},
                             {.name = "c", .contents = "123456789"}}};
  std::vector<std::string> files = rar.Volumes(10);
  ASSERT_THAT(files, SizeIs(4));
  ASSERT_OK_AND_ASSIGN(RarArchive first, Read({files[0]}));
  EXPECT_TRUE(first.is_volume);
  EXPECT_TRUE(first.is_first_volume);
  EXPECT_TRUE(first.more_volumes);
  ASSERT_OK_AND_ASSIGN(RarArchive last, Read({files[3]}));
  EXPECT_FALSE(last.is_first_volume);
  EXPECT_FALSE(last.more_volumes);
  EXPECT_EQ(last.volume_number, 3);
  // A part from an earlier volume was counted there.
  EXPECT_EQ(last.facts.files, 0);

  ASSERT_OK_AND_ASSIGN(RarArchive archive, Read(files));
  EXPECT_FALSE(archive.more_volumes);
  EXPECT_EQ(archive.facts.files, 3);
  EXPECT_EQ(archive.packed_bytes, 37);
  ASSERT_THAT(archive.members, SizeIs(3));
  EXPECT_EQ(archive.members[0].packed_size, 25);
  EXPECT_EQ(archive.members[0].unpacked_size, 25);
  EXPECT_FALSE(archive.members[0].split_after);
  EXPECT_EQ(archive.members[2].crc32, 0xCBF43926);
}

TEST_P(RarArchiveTest, RefusesVolumesThatDoNotFollow) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = std::string(35, 'a')}}};
  std::vector<std::string> files = rar.Volumes(10);
  EXPECT_THAT(Read({files[0], files[2]}).status(),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(Read({files[1], files[0]}).status(),
              StatusIs(absl::StatusCode::kDataLoss));
  // Nothing follows an archive that is whole.
  EXPECT_THAT(Read({rar.Bytes(), files[1]}).status(),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST_P(RarArchiveTest, OrdersTheVolumes) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = std::string(35, 'a')}}};
  std::vector<std::string> files = rar.Volumes(10);
  ASSERT_OK_AND_ASSIGN(std::vector<bedrock::FileDescriptor> opened,
                       Open({files[2], files[0], files[3], files[1]}));
  std::vector<const bedrock::FileDescriptor *> volumes = Pointers(opened);
  ASSERT_THAT(OrderRarVolumes(volumes), IsOk());
  EXPECT_THAT(volumes, ::testing::ElementsAre(&opened[1], &opened[3],
                                              &opened[0], &opened[2]));
}

TEST_P(RarArchiveTest, SaysWhyItCannotRead) {
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = "aaa"}},
                 .encrypted_headers = true};
  EXPECT_THAT(Read({rar.Bytes()}).status(),
              StatusIs(absl::StatusCode::kPermissionDenied));
  EXPECT_THAT(Read({"no archive"}).status(),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(RarVersion4Test, HasALimitOfBlocks) {
  std::string bytes = FakeRar{.format = 4}.Bytes();
  // Seven bytes each, which nothing is known of.
  constexpr std::string_view kBlock("\0\0\x77\0\0\x07\0", 7);
  bytes.resize(bytes.size() - kBlock.size());
  for (int i = 0; i < 4'000'000; ++i) bytes += kBlock;
  EXPECT_THAT(Read({bytes}).status(),
              StatusIs(absl::StatusCode::kUnimplemented));
}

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
  FakeRar rar = {.format = GetParam(),
                 .members = {{.name = "a", .contents = "aaa"}}};
  std::string bytes = rar.Bytes();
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
