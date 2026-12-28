// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/bytes.h"

#include <cstdint>
#include <limits>
#include <memory>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr uint64_t kMost = std::numeric_limits<uint64_t>::max();

TEST(SliceTest, HasTheBytesOfItsRange) {
  std::unique_ptr<const Bytes> whole = InMemory("abcdefgh");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> slice, Slice(*whole, 2, 4));
  EXPECT_EQ(slice->size(), 4);
  EXPECT_THAT(ReadAll(*slice), IsOkAndHolds("cdef"));
  EXPECT_THAT(ReadText(*slice, 1, 2), IsOkAndHolds("de"));
}

TEST(SliceTest, DoesNotReadBeyondItsEndThoughTheWholeGoesOn) {
  std::unique_ptr<const Bytes> whole = InMemory("abcdefgh");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> slice, Slice(*whole, 2, 4));
  EXPECT_THAT(ReadText(*slice, 3, 2), StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(ReadText(*slice, kMost, 2),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(SliceTest, RefusesARangeThatTheWholeDoesNotHave) {
  EXPECT_THAT(Slice(*InMemory("abc"), 2, 2),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(Slice(*InMemory("abc"), 2, kMost),
              StatusIs(absl::StatusCode::kOutOfRange));
}

}  // namespace
}  // namespace refold
