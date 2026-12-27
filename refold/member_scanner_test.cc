// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_scanner.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/hash.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

// Scans `data` as `members`, `piece` bytes at a time.
absl::StatusOr<std::vector<MemberReport>> Scan(
    const std::string &data, const std::vector<Member> &members, size_t piece,
    uint64_t limit = uint64_t{1} << 20) {
  Spool spool = {.directory = ::testing::TempDir(), .limit = limit};
  MemberScanner scanner(members, spool);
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
      {.size = 5, .crc32 = 0x3610A686},
      {.size = archive.size(), .crc32 = std::nullopt},
      {.size = 1, .crc32 = std::nullopt}};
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
    ASSERT_TRUE(reports[1].archive.has_value());
    ASSERT_THAT(*reports[1].archive, IsOk());
    std::string copy(archive.size() + 1, '\0');
    ASSERT_THAT(bedrock::syscalls::pread(**reports[1].archive, copy.data(),
                                         copy.size(), 0),
                IsOkAndHolds(archive.size()));
    copy.pop_back();
    EXPECT_TRUE(copy == archive) << piece;
    EXPECT_FALSE(reports[2].archive.has_value());
  }
}

TEST(MemberScannerTest, AWrongCrc32IsAnError) {
  EXPECT_THAT(Scan("hello", {{.size = 5, .crc32 = 1}}, 5),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(MemberScannerTest, TheCopiesTogetherAreNoLongerThanTheLimit) {
  std::string archive = "7z\xBC\xAF\x27\x1C";
  Member member = {.size = archive.size(), .crc32 = std::nullopt};
  ASSERT_OK_AND_ASSIGN(
      std::vector<MemberReport> reports,
      Scan(archive + archive, {member, member}, 100, 2 * archive.size() - 1));
  ASSERT_THAT(reports, SizeIs(2));
  EXPECT_THAT(*reports[0].archive, IsOk());
  EXPECT_THAT(*reports[1].archive, StatusIs(absl::StatusCode::kOutOfRange));
}

}  // namespace
}  // namespace refold
