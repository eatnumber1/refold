// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/byte_source.h"

#include <array>
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr uint64_t kNoiseBytes = 100'000;

TEST(FileSourceTest, ReadsItsStretchOfTheFileAndEnds) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("noise.bin"));
  std::array<uint8_t, 8> whole{};
  FileSource from_start(file, 0, whole.size());
  ASSERT_THAT(ReadUpTo(from_start, whole), IsOkAndHolds(8));

  std::array<uint8_t, 8> part{};
  FileSource middle(file, 2, 5);
  EXPECT_THAT(ReadUpTo(middle, part), IsOkAndHolds(5));
  EXPECT_THAT(std::span(part).first(5),
              ::testing::ElementsAreArray(std::span(whole).subspan(2, 5)));
  EXPECT_THAT(middle.Read(part), IsOkAndHolds(0));
}

TEST(FileSourceTest, AFileThatEndsTooEarlyIsAnError) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("noise.bin"));
  std::array<uint8_t, 8> bytes{};
  FileSource source(file, kNoiseBytes - 3, 5);
  EXPECT_THAT(ReadUpTo(source, bytes), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(BytesSourceTest, ReadsItsStretchAndEnds) {
  MemoryBytes bytes("abcdefgh");
  std::array<uint8_t, 8> out{};
  BytesSource middle(bytes, 2, 3);
  EXPECT_THAT(ReadUpTo(middle, out), IsOkAndHolds(3));
  EXPECT_THAT(std::span(out).first(3), ::testing::ElementsAre('c', 'd', 'e'));
  EXPECT_THAT(middle.Read(out), IsOkAndHolds(0));
  // More than there is.
  BytesSource tail(bytes, 6, 5);
  EXPECT_THAT(ReadUpTo(tail, out), IsOkAndHolds(2));
  BytesSource past(bytes, 9);
  EXPECT_THAT(ReadUpTo(past, out), IsOkAndHolds(0));
}

}  // namespace
}  // namespace refold
