// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// refold's CHD files and those of chdman, the tool that the format comes from.
#include <fcntl.h>
#include <stdlib.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/testonly/fake_disc.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAreArray;

std::string PathOf(std::string_view name) {
  return absl::StrCat(testing::TempDir(), "/", name);
}

absl::Status Chdman(std::vector<std::string> args) {
  args.insert(args.begin(), getenv("CHDMAN"));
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
  return WriteChd(disc.tracks, image, out).status();
}

TEST(ChdmanTest, ExtractsTheImageOfRefoldsFile) {
  FakeDisc disc = MixedDisc();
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

TEST(ChdmanTest, RefoldReadsItsFile) {
  FakeDisc disc = MixedDisc();
  ASSERT_THAT(
      bedrock::WriteStringToFile(PathOf("disc.bin"), TextOf(disc.image)),
      IsOk());
  // The tracks of MixedDisc.
  ASSERT_THAT(bedrock::WriteStringToFile(PathOf("disc.cue"),
                                         R"(FILE "disc.bin" BINARY
  TRACK 01 MODE1/2352
    INDEX 01 00:00:00
  TRACK 02 MODE2/2352
    PREGAP 00:02:00
    INDEX 01 00:00:33
  TRACK 03 AUDIO
    INDEX 00 00:00:51
    INDEX 01 00:01:26
  TRACK 04 AUDIO
    INDEX 01 00:01:67
    POSTGAP 00:00:03
)"),
              IsOk());
  ASSERT_THAT(Chdman({"createcd", "-f", "-i", PathOf("disc.cue"), "-o",
                      PathOf("chdman.chd")}),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, PathOf("chdman.chd"),
                                O_RDONLY));
  ASSERT_OK_AND_ASSIGN(ChdReader reader, ChdReader::Open(file));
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
}

}  // namespace
}  // namespace refold
