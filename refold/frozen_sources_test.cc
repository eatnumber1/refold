// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That what the released functions are made of did not change (README.md,
// "Freezing").
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/source_hashes.h"

namespace refold {
namespace {

TEST(FrozenSourcesTest, WhatIsFrozenDidNotChange) {
  ASSERT_OK_AND_ASSIGN(
      std::string now_text,
      bedrock::ReadFileToString("refold/function_sources.txt"));
  ASSERT_OK_AND_ASSIGN(SourceHashes now, ParseHashes(now_text));
  ASSERT_OK_AND_ASSIGN(std::string frozen_text,
                       bedrock::ReadFileToString("refold/frozen_sources.txt"));
  ASSERT_OK_AND_ASSIGN(SourceHashes frozen, ParseHashes(frozen_text));
  EXPECT_EQ(ChangedSources(frozen, now), "")
      << "A released function may not change. README.md, \"Freezing\", says "
         "what to do instead.";
}

}  // namespace
}  // namespace refold
