// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar4_reader.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/rar_archive.h"
#include "refold/stream_reader.h"
#include "refold/testonly/fake_rar.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_rar.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

std::string SecondContents() { return std::string(1'000, 'a') + "b"; }

// Two compressed files, of which the second needs the first.
std::string SolidRar() {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(1'000, 'a')},
      {.name = "b", .contents = SecondContents()}};
  return Rar(members, 4, {"-m3", "-s"});
}

class Rar4ReaderTest : public ::testing::Test {
 protected:
  absl::Status Open(const std::string &rar) {
    ASSIGN_OR_RETURN(file_, OpenBytes(rar, ::testing::TempDir()));
    volumes_ = {&*file_};
    ASSIGN_OR_RETURN(archive_, ReadRarArchive(volumes_));
    reader_ = std::make_unique<Rar4Reader>(volumes_, archive_, stop_);
    return absl::OkStatus();
  }

  absl::StatusOr<std::string> Contents() {
    std::string bytes;
    std::vector<uint8_t> buffer(100);
    while (true) {
      ASSIGN_OR_RETURN(size_t count, reader_->Read(buffer));
      if (count == 0) return bytes;
      bytes.append(buffer.begin(),
                   buffer.begin() + static_cast<ptrdiff_t>(count));
    }
  }

  std::optional<bedrock::FileDescriptor> file_;
  std::vector<const bedrock::FileDescriptor *> volumes_;
  RarArchive archive_;
  bedrock::TerminationFlag stop_;
  absl_nullable std::unique_ptr<Rar4Reader> reader_;
};

TEST_F(Rar4ReaderTest, UnpacksWhatWasPassedOverForASolidMember) {
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), IsOkAndHolds(SecondContents()));
  EXPECT_THAT(reader_->Next(), IsOkAndHolds(::testing::Eq(std::nullopt)));
}

TEST_F(Rar4ReaderTest, StopsSoonAfterASignal) {
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  stop_.Set();
  EXPECT_THAT(Contents(), StatusIs(absl::StatusCode::kCancelled));
  // Also while it passes over a member.
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(reader_->Next(), StatusIs(absl::StatusCode::kCancelled));
  EXPECT_THAT(reader_->HashVolumes(), StatusIs(absl::StatusCode::kCancelled));
}

TEST_F(Rar4ReaderTest, CannotGoOnAfterAReadThatFails) {
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::open(::testing::TempDir(), O_RDONLY | O_CLOEXEC));
  std::vector<const bedrock::FileDescriptor *> unreadable = {&directory};
  Rar4Reader reader(unreadable, archive_, stop_);
  ASSERT_THAT(reader.Next(), IsOk());
  EXPECT_TRUE(reader.can_go_on());
  EXPECT_THAT(reader.Next().status().message(),
              ::testing::HasSubstr("directory"));
  EXPECT_FALSE(reader.can_go_on());
}

// A read of a member can still give what was unpacked before a volume failed.
// There is no proof, as crux-llvm does not follow a whole decoder.
TEST_F(Rar4ReaderTest, SaysWhyItCannotPassOverAMemberToItsEnd) {
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor directory,
      bedrock::syscalls::open(::testing::TempDir(), O_RDONLY | O_CLOEXEC));
  // The last byte of the first member is in a volume that cannot be read.
  std::vector<RarMember::Part> &parts = archive_.members[0].parts;
  ASSERT_EQ(parts.size(), 1);
  --parts[0].size;
  parts.push_back({.volume = 1, .offset = 0, .size = 1});
  std::vector<const bedrock::FileDescriptor *> volumes = {volumes_.front(),
                                                          &directory};
  reader_ = std::make_unique<Rar4Reader>(volumes, archive_, stop_);
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(reader_->Next().status().message(),
              ::testing::HasSubstr("directory"));
  EXPECT_FALSE(reader_->can_go_on());
}

TEST_F(Rar4ReaderTest, GoesOnBehindAMemberWithoutItsBeginning) {
  // rar does not write one.
  FakeRar rar = {.format = 4,
                 .members = {{.name = "a", .contents = "a", .continues = true},
                             {.name = "b", .contents = "b"}}};
  ASSERT_THAT(Open(rar.Bytes()), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), StatusIs(absl::StatusCode::kDataLoss,
                                   ::testing::HasSubstr("no beginning")));
  EXPECT_TRUE(reader_->can_go_on());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), IsOkAndHolds("b"));
}

TEST_F(Rar4ReaderTest, SaysWhatTheHashesTook) {
  std::vector<RarredFile> members = {
      {.name = "a", .contents = std::string(5'000'000, 'a')}};
  ASSERT_THAT(Open(Rar(members, 4)), IsOk());
  EXPECT_EQ(reader_->hash_clocks().cpu, absl::ZeroDuration());
  ASSERT_THAT(reader_->HashVolumes(), IsOk());
  EXPECT_GT(reader_->hash_clocks().cpu, absl::ZeroDuration());
  EXPECT_GT(reader_->hash_clocks().wall, absl::ZeroDuration());
}

}  // namespace
}  // namespace refold
