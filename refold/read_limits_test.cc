// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests and not proofs: the numbers are read by the library's own functions for
// times, which work with strings and floats that crux-llvm cannot follow.
#include "refold/read_limits.h"

#include <cstddef>
#include <limits>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::DoubleEq;

TEST(ReadLimitsTest, GivesBackWhatItWrote) {
  const ReadLimits kLimits = {
      .seconds = 90, .playing_seconds = 0.25, .cores = 2};
  EXPECT_EQ(ReadLimitsText(kLimits), "open 1m30s\nplay 250ms\ncores 2\n");
  ASSERT_OK_AND_ASSIGN(ReadLimits limits,
                       ParseReadLimits(ReadLimitsText(kLimits)));
  EXPECT_THAT(limits.seconds, DoubleEq(90));
  EXPECT_THAT(limits.playing_seconds, DoubleEq(0.25));
  EXPECT_EQ(limits.cores, 2);
}

TEST(ReadLimitsTest, WhatIsLeftOutIsAsUsual) {
  ASSERT_OK_AND_ASSIGN(ReadLimits limits,
                       ParseReadLimits("\r\n  play\t7.5s \r\n\n"));
  EXPECT_THAT(limits.seconds, DoubleEq(ReadLimits().seconds));
  EXPECT_THAT(limits.playing_seconds, DoubleEq(7.5));
  EXPECT_EQ(limits.cores, ReadLimits().cores);
}

TEST(ReadLimitsTest, RefusesWhatIsNoLimit) {
  for (std::string_view text :
       {"open", "open 10", "open 10s 5s", "open 0", "open -1s", "open inf",
        "play 0s", "play inf", "cores 0", "cores 1025", "cores -1", "cores 2.5",
        "shut 10s", "open 10s\nopen 9s"}) {
    EXPECT_THAT(ParseReadLimits(text),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
  EXPECT_THAT(
      CheckReadLimits({.seconds = std::numeric_limits<double>::quiet_NaN()}),
      StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckReadLimits({.cores = 1024}), IsOk());
}

}  // namespace
}  // namespace refold
