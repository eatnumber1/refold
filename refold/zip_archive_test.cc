// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zip_archive.h"

#include <cstddef>
#include <cstdint>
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
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

absl::StatusOr<ZipArchive> Read(std::string_view bytes) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes(bytes, ::testing::TempDir()));
  return ReadZipArchive(file);
}

// An extra field with `bytes` in it.
std::string Extra(uint64_t id, std::string_view bytes) {
  return absl::StrCat(LittleEndian(id, 2), LittleEndian(bytes.size(), 2),
                      bytes);
}

// Made here, because no program of these writes two members of one name, or
// extra fields of our choice.
TEST(ReadZipArchiveTest, DescribesTheMembers) {
  FakeZip zip = {
      .members = {
          {.name = "directory/", .contents = "", .level = {}},
          {.name = "directory/a.bin",
           .contents = "aaaaaaaaaaaaaaaaaaaaaaaa",
           .extra = absl::StrCat(Extra(0x5455, "\x05"), Extra(0x7875, "ab")),
           .local_extra = Extra(0x5455, std::string(9, '\x05')),
           .attributes = 7},
          {.name = "empty", .contents = "", .extra = Extra(0x000A, "")},
          {.name = "empty", .contents = "stored", .level = {}},
          {.name = "../c", .contents = "c", .flags = 1},
      }};
  std::string bytes = zip.Bytes();
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenBytes(bytes, ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(ZipArchive archive, ReadZipArchive(file));
  ASSERT_THAT(archive.members, SizeIs(5));
  EXPECT_FALSE(archive.zip64);
  EXPECT_EQ(archive.mark, ZipMark::kNone);
  const ArchiveFacts &facts = archive.facts;
  EXPECT_EQ(facts.files, 5);
  EXPECT_EQ(facts.directories, 1);
  EXPECT_EQ(facts.empty_files, 1);
  EXPECT_EQ(facts.with_modification_time, 2);
  EXPECT_EQ(facts.with_creation_time, 2);
  EXPECT_EQ(facts.with_attributes, 1);
  EXPECT_EQ(facts.duplicate_names, 1);
  EXPECT_EQ(facts.unsafe_names, 1);
  EXPECT_EQ(facts.packed_begin, 0);
  EXPECT_EQ(facts.packed_end, bytes.find("PK\x01\x02"));

  const ZipMember &a = archive.members[1];
  EXPECT_EQ(a.name_end, ".bin");
  EXPECT_EQ(a.method, 8);
  EXPECT_EQ(a.made_by, 0x0314);
  EXPECT_EQ(a.version_needed, 20);
  EXPECT_EQ(a.unpacked_size, 24);
  EXPECT_THAT(a.extra_fields, ElementsAre(0x5455, 0x7875));
  EXPECT_FALSE(a.is_encrypted());
  EXPECT_TRUE(archive.members[4].is_encrypted());
  // Together the members are all of the file in front of the directory.
  for (size_t i = 0; i + 1 < archive.members.size(); ++i) {
    EXPECT_EQ(archive.members[i].end, archive.members[i + 1].begin);
  }
  EXPECT_EQ(archive.members.back().end, facts.packed_end);

  ASSERT_OK_AND_ASSIGN(ZipLocalHeader header, ReadLocalHeader(file, a));
  EXPECT_THAT(header.extra_fields, ElementsAre(0x5455));
  EXPECT_TRUE(header.matches_directory);
  // The fixed part, the name, and the one field.
  EXPECT_EQ(header.packed_begin, a.begin + 30 + 15 + 13);
  EXPECT_EQ(header.block.packed_size, a.packed_size);
  EXPECT_EQ(header.block.coders[0].method, Method::kDeflate);
  EXPECT_EQ(header.block.members[0].crc32, a.crc32);
  ASSERT_OK_AND_ASSIGN(header, ReadLocalHeader(file, archive.members[3]));
  EXPECT_EQ(header.block.coders[0].method, Method::kCopy);
}

TEST(ReadZipArchiveTest, ReadsTheFieldsOfInfoZip) {
  std::vector<ZippedFile> members = {
      {.name = "directory/"},
      {.name = "directory/a.bin", .contents = std::string(100, 'a')},
      {.name = "empty"}};
  std::string bytes = Zip(members, ZipProgram::kInfoZip);
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenBytes(bytes, ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(ZipArchive archive, ReadZipArchive(file));
  ASSERT_THAT(archive.members, SizeIs(3));
  EXPECT_EQ(archive.facts.directories, 1);
  EXPECT_EQ(archive.facts.empty_files, 1);
  EXPECT_EQ(archive.facts.with_modification_time, 3);
  const ZipMember &a = archive.members[1];
  // Unix, and version 3.0 of the program.
  EXPECT_EQ(a.made_by, 0x031E);
  // The times, and the numbers of the user and the group.
  EXPECT_THAT(a.extra_fields, ElementsAre(0x5455, 0x7875));
  ASSERT_OK_AND_ASSIGN(ZipLocalHeader header, ReadLocalHeader(file, a));
  EXPECT_THAT(header.extra_fields, ElementsAre(0x5455, 0x7875));
  EXPECT_TRUE(header.matches_directory);
  EXPECT_EQ(header.packed_begin + a.packed_size, a.end);
}

TEST(ReadZipArchiveTest, ReadsWhatIsWrittenInOtherWays) {
  std::vector<ZippedFile> members = {{.name = "a", .contents = "aaaaaaaaaaaa"},
                                     {.name = "b", .contents = "bbb"}};
  std::string bytes = Zip(members, ZipProgram::kInfoZip);
  ASSERT_OK_AND_ASSIGN(ZipArchive plain, Read(bytes));

  // Behind a program that unpacks it, all is that much further on.
  ASSERT_OK_AND_ASSIGN(ZipArchive behind,
                       Read(absl::StrCat("a program", bytes)));
  EXPECT_EQ(behind.facts.packed_begin, 9);
  EXPECT_EQ(behind.members[1].begin, plain.members[1].begin + 9);
  EXPECT_EQ(behind.members[1].end, plain.members[1].end + 9);

  // What looks like an end record in the comment is none.
  std::string comment = "PK\x05\x06 and more than twenty bytes after it\n";
  EXPECT_THAT(
      Read(Zip(members, ZipProgram::kInfoZip, {"-z"}, comment))->members,
      SizeIs(2));

  // Sizes that stand behind the member are known from the directory.
  ASSERT_OK_AND_ASSIGN(ZipArchive streamed,
                       Read(Zip(members, ZipProgram::kInfoZip, {"-fd"})));
  EXPECT_EQ(streamed.members[0].packed_size, plain.members[0].packed_size);
  EXPECT_EQ(streamed.members[0].flags, 8);

  // Numbers of 64 bits, for small members too.
  std::string wide = Zip(members, ZipProgram::kInfoZip, {"-fz"});
  EXPECT_FALSE(plain.zip64);
  EXPECT_FALSE(plain.members[1].zip64);
  for (std::string_view front : {"", "a program"}) {
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        OpenBytes(absl::StrCat(front, wide), ::testing::TempDir()));
    ASSERT_OK_AND_ASSIGN(ZipArchive large, ReadZipArchive(file));
    EXPECT_TRUE(large.zip64);
    EXPECT_TRUE(large.members[1].zip64);
    EXPECT_EQ(large.members[1].packed_size, plain.members[1].packed_size);
    EXPECT_EQ(large.members[1].unpacked_size, 3);
    EXPECT_EQ(large.members[1].begin,
              front.size() + wide.find("PK\x03\x04", 4));
    ASSERT_OK_AND_ASSIGN(ZipLocalHeader header,
                         ReadLocalHeader(file, large.members[1]));
    EXPECT_TRUE(header.matches_directory);
    EXPECT_EQ(header.block.packed_size, plain.members[1].packed_size);
  }
  EXPECT_THAT(Read(Zip({}, ZipProgram::k7Zip))->members, IsEmpty());
}

// Made here, because a program writes a packed size and a place of 64 bits only
// in a zip of over 4 GiB.
TEST(ReadZipArchiveTest, ReadsEveryNumberThatDoesNotFit) {
  FakeZip zip = {.members = {{.name = "a", .contents = "aaaaaaaaaaaa"},
                             {.name = "b", .contents = "bbb"}}};
  ASSERT_OK_AND_ASSIGN(ZipArchive plain, Read(zip.Bytes()));
  zip.members[1].zip64 = true;
  zip.zip64 = true;
  ASSERT_OK_AND_ASSIGN(ZipArchive large, Read(zip.Bytes()));
  EXPECT_FALSE(large.members[0].zip64);
  EXPECT_TRUE(large.members[1].zip64);
  EXPECT_EQ(large.members[1].packed_size, plain.members[1].packed_size);
  EXPECT_EQ(large.members[1].unpacked_size, 3);
  EXPECT_EQ(large.members[1].begin, plain.members[1].begin);
}

TEST(ReadZipArchiveTest, ChecksTheMarkOfTorrentZip) {
  std::vector<ZippedFile> members = {{.name = "a", .contents = "a"}};
  std::string bytes = Zip(members, ZipProgram::kTorrentZip);
  EXPECT_EQ(Read(bytes)->mark, ZipMark::kTorrentZip);
  EXPECT_EQ(Read(bytes)->comment_bytes, 22);
  // A change of the directory after it was marked.
  bytes[bytes.find("PK\x01\x02") + 12] ^= 1;
  EXPECT_EQ(Read(bytes)->mark, ZipMark::kStaleTorrentZip);
  auto with_comment = [&](std::string_view comment) {
    return Zip(members, ZipProgram::kInfoZip, {"-z"}, comment);
  };
  EXPECT_EQ(Read(with_comment("TORRENTZIPPED-\n"))->mark,
            ZipMark::kStaleTorrentZip);
  EXPECT_EQ(Read(with_comment("torrents\n"))->mark, ZipMark::kNone);
}

TEST(ReadZipArchiveTest, RefusesWhatItCannotRead) {
  EXPECT_THAT(Read("no archive at all, but longer than an end record"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Read(""), StatusIs(absl::StatusCode::kInvalidArgument));
  std::vector<ZippedFile> members = {{.name = "a", .contents = "aaaa"}};
  std::string bytes = Zip(members, ZipProgram::kInfoZip);
  // The number of this disk, behind the signature of the end record.
  std::string later_disk = bytes;
  later_disk[later_disk.size() - 18] = 1;
  EXPECT_THAT(Read(later_disk), StatusIs(absl::StatusCode::kUnimplemented));
  size_t directory = bytes.find("PK\x01\x02");
  // A part of the file is missing.
  EXPECT_THAT(Read(std::string_view(bytes).substr(20)),
              StatusIs(absl::StatusCode::kDataLoss));
  std::string damaged = bytes;
  damaged[directory] ^= 1;
  EXPECT_THAT(Read(damaged), StatusIs(absl::StatusCode::kDataLoss));
  // The name is longer than the directory.
  damaged = bytes;
  damaged[directory + 29] = 1;
  EXPECT_THAT(Read(damaged), StatusIs(absl::StatusCode::kDataLoss));
  // Another number of entries.
  damaged = bytes;
  damaged[damaged.size() - 14] = 2;
  damaged[damaged.size() - 12] = 2;
  EXPECT_THAT(Read(damaged), StatusIs(absl::StatusCode::kDataLoss));
  // The first of the two signatures of zip64.
  damaged = Zip(members, ZipProgram::kInfoZip, {"-fz"});
  damaged[damaged.find("PK\x06\x06")] ^= 1;
  EXPECT_THAT(Read(damaged), StatusIs(absl::StatusCode::kDataLoss));
}

// Made here, because no program writes so many.
TEST(ReadZipArchiveTest, KeepsAFewExtraFieldsOfAMember) {
  std::string extra;
  for (uint64_t id = 100; id < 200; ++id) extra += Extra(id, "");
  FakeZip zip = {
      .members = {{.name = "a", .extra = extra, .local_extra = extra}}};
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenBytes(zip.Bytes(), ::testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(ZipArchive archive, ReadZipArchive(file));
  auto first_ones = ::testing::AllOf(SizeIs(16), ::testing::Contains(115));
  EXPECT_THAT(archive.members[0].extra_fields, first_ones);
  ASSERT_OK_AND_ASSIGN(ZipLocalHeader header,
                       ReadLocalHeader(file, archive.members[0]));
  EXPECT_THAT(header.extra_fields, first_ones);
}

TEST(ReadZipArchiveTest, RefusesMoreThanAMillionMembers) {
  // The same entry of a directory each time, which no program writes.
  std::string one = FakeZip{.members = {{.name = "a", .level = {}}}}.Bytes();
  size_t begin = one.find("PK\x01\x02");
  std::string entry = one.substr(begin, 47);
  std::string bytes = one.substr(0, begin);
  constexpr uint64_t kCount = 1'000'001;
  for (uint64_t i = 0; i < kCount; ++i) bytes += entry;
  std::string end = one.substr(begin + 47);
  end.replace(8, 8,
              absl::StrCat(LittleEndian(kCount & 0xFFFF, 2),
                           LittleEndian(kCount & 0xFFFF, 2),
                           LittleEndian(kCount * 47, 4)));
  EXPECT_THAT(Read(bytes + end),
              StatusIs(absl::StatusCode::kUnimplemented, HasSubstr("million")));
}

// Made here, because no program puts members in one place.
TEST(ReadLocalHeaderTest, RefusesAMemberThatHasNoRoom) {
  auto header_of = [](const FakeZip &zip,
                      size_t index) -> absl::StatusOr<ZipLocalHeader> {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     OpenBytes(zip.Bytes(), ::testing::TempDir()));
    ASSIGN_OR_RETURN(ZipArchive archive, ReadZipArchive(file));
    return ReadLocalHeader(file, archive.members[index]);
  };
  std::string contents(100, 'a');
  FakeZip zip = {.members = {{.name = "a", .contents = contents, .level = {}},
                             {.name = "b", .contents = contents, .level = {}}}};
  EXPECT_THAT(header_of(zip, 1), IsOk());
  // Two members in one place, as in a bomb.
  zip.members[1].offset = 0;
  EXPECT_THAT(header_of(zip, 0),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("no room")));
  // One in the other.
  zip.members[1].offset = 60;
  EXPECT_THAT(header_of(zip, 0), StatusIs(absl::StatusCode::kDataLoss,
                                          HasSubstr("lies in the one after")));
  EXPECT_THAT(header_of(zip, 1),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("no header")));
  // Behind all others, and outside of the file.
  zip.members[1].offset = 1'000'000;
  EXPECT_THAT(header_of(zip, 0), IsOk());
  EXPECT_THAT(header_of(zip, 1),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("no room")));
}

TEST(ReadZipArchiveTest, KnowsTorrentZipsOwnZipFromOthers) {
  for (const auto &[name, mark] :
       std::vector<std::pair<std::string_view, ZipMark>>{
           {"torrentzip.zip", ZipMark::kTorrentZip},
           {"info_zip.zip", ZipMark::kNone},
           {"7zip_deflate.zip", ZipMark::kNone}}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile(name));
    ASSERT_OK_AND_ASSIGN(ZipArchive archive, ReadZipArchive(file));
    EXPECT_THAT(archive.members, SizeIs(2));
    EXPECT_EQ(archive.mark, mark);
  }
}

TEST(ReadLocalHeaderTest, SkipsTheHeaderOfLzma) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("lzma.zip"));
  ASSERT_OK_AND_ASSIGN(ZipArchive archive, ReadZipArchive(file));
  const ZipMember &member = archive.members[0];
  ASSERT_OK_AND_ASSIGN(ZipLocalHeader header, ReadLocalHeader(file, member));
  EXPECT_EQ(header.block.coders[0].method, Method::kLzma);
  EXPECT_THAT(header.block.coders[0].props, SizeIs(5));
  EXPECT_EQ(header.block.packed_size, member.packed_size - 9);
}

}  // namespace
}  // namespace refold
