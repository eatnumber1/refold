// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_7z.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/sdk.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::SizeIs;

absl::StatusOr<Archive7z> ReadTestArchive(std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file, OpenTestFile(name));
  return ReadArchive7z(file);
}

// Reads an archive whose bytes are `contents`.
absl::StatusOr<Archive7z> ReadBytes(std::string_view contents) {
  ASSIGN_OR_RETURN(std::string directory,
                   bedrock::MakeTempDirectory(::testing::TempDir(), "refold"));
  absl::Cleanup remove = [&] { bedrock::RemoveAll(directory); };
  std::string path = absl::StrCat(directory, "/a.7z");
  RETURN_IF_ERROR(bedrock::WriteStringToFile(path, contents));
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, path, O_RDONLY));
  return ReadArchive7z(file);
}

TEST(ReadArchive7zTest, DescribesASolidBlock) {
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadTestArchive("lzma.7z"));
  ASSERT_THAT(archive.blocks, SizeIs(1));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  ASSERT_THAT(block.coders, SizeIs(1));
  EXPECT_EQ(block.coders[0].method, Method::kLzma);
  EXPECT_EQ(block.unpacked_size(), 700'000);
  EXPECT_THAT(block.members, ElementsAre(Field(&Member::size, 100'000),
                                         Field(&Member::size, 600'000)));
  EXPECT_THAT(block.members,
              ::testing::Each(Field(&Member::crc32, Ne(std::nullopt))));
}

TEST(ReadArchive7zTest, FindsEachBlockOfAnArchiveThatIsNotSolid) {
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadTestArchive("separate.7z"));
  ASSERT_THAT(archive.blocks, SizeIs(2));
  ASSERT_OK_AND_ASSIGN(Block noise, archive.blocks[0]);
  ASSERT_OK_AND_ASSIGN(Block text, archive.blocks[1]);
  EXPECT_THAT(noise.members, ElementsAre(Field(&Member::size, 100'000)));
  EXPECT_THAT(text.members, ElementsAre(Field(&Member::size, 600'000)));
  EXPECT_EQ(text.inputs[0].offset, noise.inputs[0].offset + noise.packed_size);
}

TEST(ReadArchive7zTest, FindsThePackedBytesInTheFile) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("copy.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  EXPECT_EQ(block.packed_size, 100'000);
  std::vector<uint8_t> packed(block.packed_size);
  FileSource in_archive(file, block.inputs[0].offset, block.packed_size);
  ASSERT_THAT(ReadUpTo(in_archive, packed), ::absl_testing::IsOk());

  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor noise,
                       OpenTestFile("noise.bin"));
  std::vector<uint8_t> member(packed.size());
  FileSource loose(noise, 0, member.size());
  ASSERT_THAT(ReadUpTo(loose, member), ::absl_testing::IsOk());
  EXPECT_EQ(packed, member);
}

TEST(ReadArchive7zTest, LinksTheFourStreamsOfBcj2) {
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadTestArchive("bcj2.7z"));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  ASSERT_THAT(block.coders, SizeIs(4));
  const Coder &main = block.coders[block.main_coder];
  EXPECT_EQ(main.method, Method::kBcj2);
  ASSERT_THAT(main.inputs, SizeIs(4));
  // The code, the call and the jump targets come from LZMA coders, and which
  // of them were taken out from the file.
  std::vector<std::optional<size_t>> from;
  uint64_t streams = 0;
  for (size_t input : main.inputs) {
    std::optional<size_t> coder = block.inputs[input].coder;
    from.push_back(coder);
    if (coder.has_value()) streams += block.coders[*coder].unpacked_size;
  }
  EXPECT_THAT(from, ElementsAre(Ne(std::nullopt), Ne(std::nullopt),
                                Ne(std::nullopt), std::nullopt));
  EXPECT_EQ(streams, block.unpacked_size());
}

TEST(ReadArchive7zTest, CountsWhatTheHeaderListsOfItsFiles) {
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadTestArchive("names.7z"));
  const ArchiveFacts &facts = archive.facts;
  EXPECT_EQ(facts.files, 8);
  EXPECT_EQ(facts.directories, 1);
  EXPECT_EQ(facts.empty_files, 1);
  EXPECT_EQ(facts.with_modification_time, 8);
  EXPECT_EQ(facts.with_creation_time, 0);
  EXPECT_EQ(facts.with_attributes, 8);
  // "same" twice.
  EXPECT_EQ(facts.duplicate_names, 1);
  // "drive:", "../up" and "/root", but not "dots..".
  EXPECT_EQ(facts.unsafe_names, 3);
  // -mtm-.
  ASSERT_OK_AND_ASSIGN(archive, ReadTestArchive("copy.7z"));
  EXPECT_EQ(archive.facts.with_modification_time, 0);
  EXPECT_EQ(archive.facts.packed_begin, 32);
  EXPECT_EQ(archive.facts.packed_end, 32 + 100'000);
}

TEST(ReadArchive7zTest, SaysWhyAFileCannotBeRead) {
  EXPECT_THAT(ReadBytes("not an archive, but longer than a 7z start header"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ReadTestArchive("encrypted_header.7z"),
              StatusIs(absl::StatusCode::kUnimplemented));
  ASSERT_OK_AND_ASSIGN(std::string whole,
                       bedrock::ReadFileToString(TestFilePath("copy.7z")));
  EXPECT_THAT(ReadBytes(std::string_view(whole).substr(0, whole.size() - 1)),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ReadArchive7zTest, AFailedReadIsReportedAsItself) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, ::testing::TempDir(),
                                O_RDONLY | O_DIRECTORY));
  absl::Status status = ReadArchive7z(directory).status();
  EXPECT_THAT(status.message(), HasSubstr("pread"));
}

std::string LittleEndian(uint64_t value, size_t bytes) {
  std::string out;
  for (size_t i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>(value >> (8 * i) & 0xFF));
  }
  return out;
}

uint32_t CrcOf(std::string_view bytes) {
  Crc32 crc;
  crc.Update(bedrock::BlobOf(bytes));
  return crc.value();
}

std::string ArchiveWithHeader(std::string_view header,
                              std::string_view packed) {
  using namespace std::string_view_literals;
  std::string start = absl::StrCat(LittleEndian(packed.size(), 8),
                                   LittleEndian(header.size(), 8),
                                   LittleEndian(CrcOf(header), 4));
  return absl::StrCat("7z\xBC\xAF\x27\x1C\x00\x04"sv,
                      LittleEndian(CrcOf(start), 4), start, packed, header);
}

// The longest form of a number in a header.
std::string NumberInHeader(uint64_t value) {
  return absl::StrCat("\xFF", LittleEndian(value, 8));
}

// An archive with one block of `coders` coders, described by `folder`, over
// one packed byte (7-Zip's DOC/7zFormat.txt).
std::string ArchiveWithFolder(std::string_view folder, size_t coders) {
  using namespace std::string_view_literals;
  std::string header = absl::StrCat(
      // Header, MainStreamsInfo, PackInfo: one stream at 0, 1 byte.
      "\x01\x04\x06\x00\x01\x09\x01\x00"sv,
      // UnpackInfo, Folder: one, here; each coder unpacks to 1 byte.
      "\x07\x0B\x01\x00"sv, folder, "\x0C"sv, std::string(coders, '\x01'),
      // The ends of UnpackInfo, MainStreamsInfo and Header.
      "\x00\x00\x00"sv);
  return ArchiveWithHeader(header, "x");
}

// Compressed, such a header takes a few KiB.
TEST(ReadArchive7zTest, RefusesTooManyBlocks) {
  using namespace std::string_view_literals;
  constexpr size_t kBlocks = 1'000'001;
  std::string folders;
  for (size_t i = 0; i < kBlocks; ++i) folders += "\x01\x01\x00"sv;
  std::string number = NumberInHeader(kBlocks);
  std::string nothing(kBlocks, '\0');
  std::string header = absl::StrCat(
      // Header, MainStreamsInfo, PackInfo: empty streams at 0.
      "\x01\x04\x06\x00"sv, number, "\x09"sv, nothing, "\x00"sv,
      // UnpackInfo, Folder: here, one Copy coder in each.
      "\x07\x0B"sv, number, "\x00"sv, folders, "\x0C"sv, nothing,
      // The ends of UnpackInfo, MainStreamsInfo and Header.
      "\x00\x00\x00"sv);
  EXPECT_THAT(ReadBytes(ArchiveWithHeader(header, "")),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ReadArchive7zTest, RefusesTooManyFiles) {
  using namespace std::string_view_literals;
  // The second fails before all its files are in memory.
  for (auto [files, message] : {std::pair(size_t{10'000'001}, "ten million"),
                                std::pair(size_t{1} << 28, "a GiB")}) {
    std::string empty((files + 7) / 8, '\xFF');
    std::string header = absl::StrCat(
        // Header, FilesInfo, EmptyStream: all of them.
        "\x01\x05"sv, NumberInHeader(files), "\x0E"sv,
        NumberInHeader(empty.size()), empty,
        // The ends of FilesInfo and Header.
        "\x00\x00"sv);
    EXPECT_THAT(ReadBytes(ArchiveWithHeader(header, "")),
                StatusIs(absl::StatusCode::kOutOfRange, HasSubstr(message)))
        << files;
  }
}

TEST(ReadArchive7zTest, RefusesCodersLinkedInACircle) {
  using namespace std::string_view_literals;
  // Three Copy coders, each with the id 0 in one byte. The first two read each
  // other, and the third, which is the block's output, reads the file.
  constexpr std::string_view kCopies = "\x03\x01\x00\x01\x00\x01\x00"sv;
  ASSERT_OK_AND_ASSIGN(Archive7z circle,
                       ReadBytes(ArchiveWithFolder(
                           absl::StrCat(kCopies, "\x00\x01\x01\x00"sv), 3)));
  ASSERT_THAT(circle.blocks, SizeIs(1));
  EXPECT_THAT(circle.blocks[0], StatusIs(absl::StatusCode::kDataLoss));

  // The same coders in a row.
  ASSERT_OK_AND_ASSIGN(Archive7z row,
                       ReadBytes(ArchiveWithFolder(
                           absl::StrCat(kCopies, "\x00\x01\x01\x02"sv), 3)));
  ASSERT_THAT(row.blocks, SizeIs(1));
  EXPECT_THAT(row.blocks[0], ::absl_testing::IsOk());
}

TEST(ReadArchive7zTest, ABlockOfTooManyCodersLeavesTheArchiveReadable) {
  using namespace std::string_view_literals;
  ASSERT_OK_AND_ASSIGN(
      Archive7z archive,
      ReadBytes(ArchiveWithFolder("\x05\x01\x00\x01\x00\x01\x00\x01\x00\x01\x00"
                                  "\x00\x01\x01\x02\x02\x03\x03\x04"sv,
                                  5)));
  ASSERT_THAT(archive.blocks, SizeIs(1));
  EXPECT_THAT(archive.blocks[0], StatusIs(absl::StatusCode::kUnimplemented));
}

}  // namespace
}  // namespace refold
