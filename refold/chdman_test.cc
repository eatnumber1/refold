// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// refold's CHD files and those of chdman, the tool that the format comes from.
#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/testonly/fake_disc.h"
#include "refold/testonly/file_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAreArray;

struct ReadFile {
  std::unique_ptr<const Bytes> bytes;
};
// A reader, and before it the file that it reads.
class OpenedChd : private ReadFile, public ChdReader {
 public:
  OpenedChd(std::unique_ptr<const Bytes> file, ChdReader reader)
      : ReadFile{std::move(file)}, ChdReader(std::move(reader)) {}
};

absl::StatusOr<OpenedChd> OpenChd(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BytesOf(file));
  ASSIGN_OR_RETURN(ChdReader reader, ChdReader::Open(*bytes));
  return OpenedChd(std::move(bytes), std::move(reader));
}

std::string PathOf(std::string_view name) {
  return absl::StrCat(testing::TempDir(), "/", name);
}

std::string_view &ChdmanPath() {
  static std::string_view path;
  return path;
}

absl::Status Chdman(std::vector<std::string> args) {
  args.emplace(args.begin(), ChdmanPath());
  return bedrock::RunCommand(args);
}

std::string_view TextOf(std::span<const uint8_t> bytes) {
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

absl::Status WriteWithRefold(const FakeDisc &disc) {
  RETURN_IF_ERROR(
      bedrock::WriteStringToFile(PathOf("in.bin"), TextOf(disc.image)));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor in,
                   bedrock::syscalls::openat(bedrock::DirFd::kCwd,
                                             PathOf("in.bin"), O_RDONLY));
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("refold.chd"),
                                O_RDWR | O_CREAT | O_TRUNC, 0600));
  FileSource image(in, 0, disc.image.size());
  RETURN_IF_ERROR(
      bedrock::WriteStringToFile(PathOf("in.sub"), TextOf(disc.subchannel)));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor in_subchannel,
                   bedrock::syscalls::openat(bedrock::DirFd::kCwd,
                                             PathOf("in.sub"), O_RDONLY));
  FileSource subchannel(in_subchannel, 0, disc.subchannel.size());
  return WriteChd(disc.tracks, image,
                  disc.subchannel.empty() ? nullptr : &subchannel, out)
      .status();
}

class ChdmanTest : public testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Discs, ChdmanTest, testing::ValuesIn(kFakeDiscs),
                         [](const auto &test) {
                           return std::string(test.param);
                         });

TEST_P(ChdmanTest, ExtractsTheImageOfRefoldsFile) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc(GetParam()));
  ASSERT_THAT(WriteWithRefold(disc), IsOk());

  // Checks both SHA-1s of the file.
  EXPECT_THAT(Chdman({"verify", "-i", PathOf("refold.chd")}), IsOk());
  ASSERT_THAT(Chdman({"extractcd", "-f", "-i", PathOf("refold.chd"), "-o",
                      PathOf("out.cue"), "-ob", PathOf("out.bin")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string extracted,
                       bedrock::ReadFileToString(PathOf("out.bin")));
  EXPECT_TRUE(extracted == TextOf(disc.image));
}

TEST_P(ChdmanTest, RefoldReadsItsFile) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadDisc(GetParam()));
  ASSERT_THAT(Chdman({"createcd", "-f", "-i", disc.sheet_path, "-o",
                      PathOf("chdman.chd")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("chdman.chd"),
                                O_RDONLY));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  ASSERT_EQ(reader.image_bytes(), disc.image.size());
  std::vector<uint8_t> read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);

  // The SHA-1 of the frames, then the one that covers the tracks' texts too.
  ASSERT_THAT(WriteWithRefold(disc), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string chdmans,
                       bedrock::ReadFileToString(PathOf("chdman.chd")));
  ASSERT_OK_AND_ASSIGN(std::string refolds,
                       bedrock::ReadFileToString(PathOf("refold.chd")));
  EXPECT_THAT(refolds.substr(64, 40), ElementsAreArray(chdmans.substr(64, 40)));
  EXPECT_LE(refolds.size(), chdmans.size());
}

TEST(ChdmanGdRomTest, AGdRomSurvivesBothWays) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadGdDisc());
  ASSERT_THAT(WriteWithRefold(disc), IsOk());
  EXPECT_THAT(Chdman({"verify", "-i", PathOf("refold.chd")}), IsOk());
  ASSERT_THAT(Chdman({"extractcd", "-f", "-i", PathOf("refold.chd"), "-o",
                      PathOf("out.gdi")}),
              IsOk());
  std::string extracted;
  for (std::string_view name :
       {"out01.bin", "out02.raw", "out03.bin", "out04.raw", "out05.bin"}) {
    ASSERT_OK_AND_ASSIGN(std::string file,
                         bedrock::ReadFileToString(PathOf(name)));
    absl::StrAppend(&extracted, file);
  }
  EXPECT_TRUE(extracted == TextOf(disc.image));

  ASSERT_THAT(Chdman({"createcd", "-f", "-i", disc.sheet_path, "-o",
                      PathOf("chdman.chd")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("chdman.chd"),
                                O_RDONLY));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(file));
  EXPECT_THAT(reader.tracks(), ElementsAreArray(disc.tracks));
  std::vector<uint8_t> read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
  // Both SHA-1s.
  ASSERT_OK_AND_ASSIGN(std::string chdmans,
                       bedrock::ReadFileToString(PathOf("chdman.chd")));
  ASSERT_OK_AND_ASSIGN(std::string refolds,
                       bedrock::ReadFileToString(PathOf("refold.chd")));
  EXPECT_THAT(refolds.substr(64, 40), ElementsAreArray(chdmans.substr(64, 40)));
}

// The gaps of a cue sheet come at the end of the track before, and that of the
// first track of high density after the padding, where no text says so.
TEST(ChdmanGdRomTest, AGapThatIsNotReadIsNotPassedOver) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadGdDisc());
  std::vector<uint8_t> read(disc.image.size());
  for (std::string_view name : {"redump", "redump_gap"}) {
    ASSERT_THAT(Chdman({"createcd", "-f", "-i",
                        absl::StrCat("refold/testonly/discs/", name, ".cue"),
                        "-o", PathOf("chdman.chd")}),
                IsOk());
    ASSERT_OK_AND_ASSIGN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("chdman.chd"),
                                  O_RDONLY));
    ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(file));
    ASSERT_EQ(reader.image_bytes(), disc.image.size());
    ASSERT_THAT(reader.Read(0, read), IsOk());
    bool is_right = name == "redump";
    EXPECT_EQ(read == disc.image, is_right);
    EXPECT_THAT(reader.Check(),
                StatusIs(is_right ? absl::StatusCode::kOk
                                  : absl::StatusCode::kUnimplemented));
  }
}

// A cue sheet has no subchannel data, so these are with the .toc files of
// cdrdao. They have big-endian audio and each sector's channels after it.
TEST(ChdmanCloneCdTest, SubchannelDataSurvivesBothWays) {
  ASSERT_OK_AND_ASSIGN(FakeDisc disc, LoadCloneCdDisc());
  std::string frames;
  size_t sector = 0;
  for (const ChdTrack &track : disc.tracks) {
    for (uint64_t i = 0; i < track.sectors; ++i, ++sector) {
      std::string bytes(TextOf(disc.image).substr(sector * 2352, 2352));
      if (track.type == CdSheet::TrackType::kAudio) {
        for (size_t j = 0; j < bytes.size(); j += 2) {
          std::swap(bytes[j], bytes[j + 1]);
        }
      }
      absl::StrAppend(&frames, bytes,
                      TextOf(disc.subchannel).substr(sector * 96, 96));
    }
  }

  ASSERT_THAT(WriteWithRefold(disc), IsOk());
  EXPECT_THAT(Chdman({"verify", "-i", PathOf("refold.chd")}), IsOk());
  ASSERT_THAT(Chdman({"extractcd", "-f", "-i", PathOf("refold.chd"), "-o",
                      PathOf("out.toc"), "-ob", PathOf("out.bin")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::string extracted,
                       bedrock::ReadFileToString(PathOf("out.bin")));
  EXPECT_TRUE(extracted == frames);

  ASSERT_THAT(Chdman({"createcd", "-f", "-i", PathOf("out.toc"), "-o",
                      PathOf("chdman.chd")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("chdman.chd"),
                                O_RDONLY));
  ASSERT_OK_AND_ASSIGN(OpenedChd reader, OpenChd(file));
  ASSERT_EQ(reader.tracks().size(), disc.tracks.size());
  for (const ChdTrack &track : reader.tracks()) {
    EXPECT_EQ(track.subchannel, ChdTrack::Subchannel::kRwRaw);
  }
  ASSERT_EQ(reader.image_bytes(), disc.image.size());
  std::vector<uint8_t> read(disc.image.size());
  ASSERT_THAT(reader.Read(0, read), IsOk());
  EXPECT_TRUE(read == disc.image);
  ASSERT_EQ(reader.subchannel_bytes(), disc.subchannel.size());
  read.resize(disc.subchannel.size());
  ASSERT_THAT(reader.ReadSubchannel(0, read), IsOk());
  EXPECT_TRUE(read == disc.subchannel);
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  testing::InitGoogleTest(&argc, argv);
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() != 1) {
    absl::FPrintF(stderr, "usage: chdman_test CHDMAN\n");
    return 2;
  }
  refold::ChdmanPath() = arguments[0];
  return RUN_ALL_TESTS();
}
