// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar4_reader.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
#include "refold/testonly/rar3_encoder.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// Two compressed files, of which the second needs the first.
FakeRar SolidRar() {
  Rar3Encoder encoder(1);
  FakeRar rar = {.format = 4, .solid = true};
  for (std::string_view contents : {"the first of them", "the second one"}) {
    bool solid = !rar.members.empty();
    encoder.Begin(solid);
    encoder.Add({.contents = contents});
    rar.members.push_back({.name = "a",
                           .contents = std::string(contents),
                           .packed = encoder.End(),
                           .method = 3,
                           .solid = solid});
  }
  return rar;
}

class Rar4ReaderTest : public ::testing::Test {
 protected:
  absl::Status Open(const FakeRar &rar) {
    ASSIGN_OR_RETURN(file_, OpenBytes(rar.Bytes(), ::testing::TempDir()));
    volumes_ = {&*file_};
    ASSIGN_OR_RETURN(archive_, ReadRarArchive(volumes_));
    reader_.emplace(volumes_, archive_, stop_);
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
  std::optional<Rar4Reader> reader_;
};

TEST_F(Rar4ReaderTest, UnpacksWhatWasPassedOverForASolidMember) {
  ASSERT_THAT(Open(SolidRar()), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), IsOkAndHolds("the second one"));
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

TEST_F(Rar4ReaderTest, GoesOnBehindAMemberWithoutItsBeginning) {
  ASSERT_THAT(
      Open({.format = 4,
            .members = {{.name = "a", .contents = "a", .continues = true},
                        {.name = "b", .contents = "b"}}}),
      IsOk());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), StatusIs(absl::StatusCode::kDataLoss,
                                   ::testing::HasSubstr("no beginning")));
  EXPECT_TRUE(reader_->can_go_on());
  ASSERT_THAT(reader_->Next(), IsOk());
  EXPECT_THAT(Contents(), IsOkAndHolds("b"));
}

TEST_F(Rar4ReaderTest, SaysWhatTheHashesTook) {
  ASSERT_THAT(Open({.format = 4,
                    .members = {{.name = "a",
                                 .contents = std::string(5'000'000, 'a')}}}),
              IsOk());
  EXPECT_EQ(reader_->hash_clocks().cpu, absl::ZeroDuration());
  ASSERT_THAT(reader_->HashVolumes(), IsOk());
  EXPECT_GT(reader_->hash_clocks().cpu, absl::ZeroDuration());
  EXPECT_GT(reader_->hash_clocks().wall, absl::ZeroDuration());
}

}  // namespace
}  // namespace refold
