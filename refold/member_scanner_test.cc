// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_scanner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/cd_image_scanner.h"
#include "refold/cd_sector.h"
#include "refold/core/testonly/answers.h"
#include "refold/hash.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Optional;
using ::testing::SizeIs;

// Scans `data` as `members`, `piece` bytes at a time.
absl::StatusOr<std::vector<MemberReport>> Scan(
    const std::string &data, const std::vector<Member> &members, size_t piece,
    uint64_t limit = uint64_t{1} << 20) {
  Spool spool = {.directory = ::testing::TempDir(), .limit = limit};
  MemberAllowance allowance;
  MemberScanner scanner(members, spool, allowance);
  std::span<const uint8_t> rest = bedrock::BlobOf(data);
  while (!rest.empty()) {
    size_t count = std::min(piece, rest.size());
    RETURN_IF_ERROR(scanner.Update(rest.first(count)));
    rest = rest.subspan(count);
  }
  return scanner.TakeReports();
}

TEST(MemberScannerTest, TakesTheMembersApartHoweverTheyArrive) {
  ASSERT_OK_AND_ASSIGN(std::string archive,
                       bedrock::ReadFileToString(TestFilePath("ppmd.7z")));
  std::vector<Member> members = {
      {.size = 5, .crc32 = 0x3610A686, .name_end = {}},
      {.size = archive.size(), .crc32 = {}, .name_end = {}},
      {.size = 1, .crc32 = {}, .name_end = {}}};
  std::string data = "hello" + archive + "!";
  Blake3 hash;
  hash.Update(bedrock::BlobOf(archive));
  // In the pieces of 4 bytes, the archive's signature is cut.
  for (size_t piece : std::vector<size_t>{1, 4, 5, 7, data.size()}) {
    ASSERT_OK_AND_ASSIGN(std::vector<MemberReport> reports,
                         Scan(data, members, piece));
    ASSERT_THAT(reports, SizeIs(3));
    EXPECT_EQ(reports[0].type.name, "text");
    EXPECT_EQ(reports[0].crc32, 0x3610A686);
    EXPECT_FALSE(reports[0].archive.has_value());
    EXPECT_EQ(reports[1].size, archive.size());
    EXPECT_EQ(reports[1].blake3, hash.Hex());
    EXPECT_EQ(reports[1].type.name, "7z");
    ASSERT_OK_AND_ASSIGN(absl::StatusOr<bedrock::FileDescriptor> kept,
                         Present(std::move(reports[1].archive)));
    ASSERT_THAT(kept, IsOk());
    std::string copy(archive.size() + 1, '\0');
    ASSERT_THAT(bedrock::syscalls::pread(*kept, copy.data(), copy.size(), 0),
                IsOkAndHolds(archive.size()));
    copy.pop_back();
    EXPECT_TRUE(copy == archive) << piece;
    EXPECT_FALSE(reports[2].archive.has_value());
  }
}

TEST(MemberScannerTest, AWrongCrc32IsAnError) {
  EXPECT_THAT(Scan("hello", {{.size = 5, .crc32 = 1, .name_end = {}}}, 5),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(MemberScannerTest, TheCopiesTogetherAreNoLongerThanTheLimit) {
  std::string archive = "7z\xBC\xAF\x27\x1C";
  Member member = {.size = archive.size(), .crc32 = {}, .name_end = {}};
  ASSERT_OK_AND_ASSIGN(
      std::vector<MemberReport> reports,
      Scan(archive + archive, {member, member}, 100, 2 * archive.size() - 1));
  ASSERT_THAT(reports, SizeIs(2));
  EXPECT_THAT(reports[0].archive, Optional(IsOk()));
  EXPECT_THAT(reports[1].archive,
              Optional(StatusIs(absl::StatusCode::kOutOfRange)));
}

TEST(MemberScannerTest, ScansAnImageOfACdHoweverItArrives) {
  constexpr size_t kBoth = size_t{51} * kCdSectorBytes;
  static_assert(kBoth % 2448 == 0);
  // A data sector, and a track of audio that only its name shows.
  std::vector<uint8_t> payload(CdPayloadBytes(CdSectorKind::kMode1), 7);
  std::string image(2 * kCdSectorBytes, '\0');
  std::array<uint8_t, kCdSectorBytes> sector{};
  ASSERT_THAT(RebuildCdSector(CdSectorKind::kMode1, {0, 2, 0}, payload, sector),
              IsOk());
  absl::c_copy(sector, image.begin());
  std::string audio(kCdSectorBytes, '\0');
  std::vector<Member> members = {
      {.size = 1, .crc32 = {}, .name_end = ".bin"},
      {.size = image.size(), .crc32 = {}, .name_end = ".xyz"},
      {.size = audio.size(), .crc32 = {}, .name_end = ".BIN"},
      {.size = audio.size(), .crc32 = {}, .name_end = ".xyz"},
      {.size = 2448, .crc32 = {}, .name_end = ".img"},
      // Whole sectors of both lengths.
      {.size = kBoth, .crc32 = {}, .name_end = ".bin"}};
  std::string data =
      absl::StrCat("x", image, audio, audio, std::string_view(audio),
                   std::string(96 + kBoth, '\0'));
  for (size_t piece : std::vector<size_t>{1, 5, 1000, data.size()}) {
    ASSERT_OK_AND_ASSIGN(std::vector<MemberReport> reports,
                         Scan(data, members, piece));
    ASSERT_THAT(reports, SizeIs(6));
    EXPECT_FALSE(reports[0].cd_image.has_value());
    ASSERT_OK_AND_ASSIGN(absl::StatusOr<CdImageCounts> data_track,
                         Present(reports[1].cd_image));
    ASSERT_THAT(data_track, IsOk());
    EXPECT_EQ(data_track->mode1.exact, 1) << piece;
    EXPECT_EQ(data_track->silent_sectors, 1);
    EXPECT_FALSE(reports[1].may_have_subchannels);
    ASSERT_OK_AND_ASSIGN(absl::StatusOr<CdImageCounts> sound_track,
                         Present(reports[2].cd_image));
    ASSERT_THAT(sound_track, IsOk());
    EXPECT_EQ(sound_track->silent_sectors, 1);
    EXPECT_FALSE(reports[2].may_have_subchannels);
    EXPECT_FALSE(reports[3].cd_image.has_value());
    EXPECT_FALSE(reports[4].cd_image.has_value());
    EXPECT_TRUE(reports[4].may_have_subchannels);
    EXPECT_TRUE(reports[5].cd_image.has_value());
    EXPECT_FALSE(reports[5].may_have_subchannels);
  }
}

TEST(MemberScannerTest, LooksIntoNoMoreThanItIsAllowed) {
  std::string archive = "7z\xBC\xAF\x27\x1C";
  std::string image(kCdSectorBytes, '\0');
  Member an_archive = {.size = archive.size(), .crc32 = {}, .name_end = {}};
  Member an_image = {.size = image.size(), .crc32 = {}, .name_end = ".bin"};
  std::vector<Member> members = {an_archive, an_image, an_archive, an_image};
  std::string data = archive + image + archive + image;
  Spool spool = {.directory = ::testing::TempDir(), .limit = 100};
  // Shared by two scanners: four for the first, and one for the second.
  MemberAllowance allowance = {.listed = 0, .opened = 5};
  MemberScanner first(members, spool, allowance);
  ASSERT_THAT(first.Update(bedrock::BlobOf(data)), IsOk());
  EXPECT_THAT(first.TakeReports(), SizeIs(4));
  EXPECT_EQ(first.unopened(), 0);
  MemberScanner second(members, spool, allowance);
  ASSERT_THAT(second.Update(bedrock::BlobOf(data)), IsOk());
  EXPECT_THAT(second.TakeReports(), SizeIs(1));
  EXPECT_EQ(second.unopened(), 3);
  EXPECT_THAT(second.TakeMoreMembers(), SizeIs(2));
}

TEST(MemberScannerTest, AnImageHasAtLeastOneSector) {
  std::string sync("\0\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\0", 12);
  ASSERT_OK_AND_ASSIGN(
      std::vector<MemberReport> reports,
      Scan(sync, {{.size = sync.size(), .crc32 = {}, .name_end = {}}}, 100));
  EXPECT_FALSE(reports[0].cd_image.has_value());
}

TEST(MemberScannerTest, CountsMembersPastThoseItLists) {
  std::vector<Member> members(5, {.size = 1, .crc32 = {}, .name_end = {}});
  std::string data(members.size(), 'x');
  std::string archive = "7z\xBC\xAF\x27\x1C";
  members.push_back({.size = archive.size(), .crc32 = {}, .name_end = {}});
  data += archive;
  Spool spool = {.directory = ::testing::TempDir(), .limit = 100};
  MemberAllowance allowance = {.listed = 3, .opened = 1};
  MemberScanner scanner(members, spool, allowance);
  ASSERT_THAT(scanner.Update(bedrock::BlobOf(data)), IsOk());
  std::vector<MemberReport> reports = scanner.TakeReports();
  // The archive is listed all the same.
  ASSERT_THAT(reports, SizeIs(4));
  EXPECT_TRUE(reports.back().archive.has_value());
  std::vector<MemberCount> more = scanner.TakeMoreMembers();
  ASSERT_THAT(more, SizeIs(1));
  EXPECT_EQ(more[0].type.name, "text");
  EXPECT_EQ(more[0].members, 2);
  EXPECT_EQ(more[0].bytes, 2);
  EXPECT_EQ(more[0].size_bits, 1);
}

}  // namespace
}  // namespace refold
