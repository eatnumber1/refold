// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: tried static checks and crux-llvm, which do not run the linked
// ASan and UBSan runtimes; only running the sanitized binary shows that both
// stop a test.
#include <limits>
#include <memory>

#include "gtest/gtest.h"

namespace {

TEST(SanitizeRuntimeTest, StopsOnUseAfterFree) {
  auto owner = std::make_unique<volatile int>();
  volatile int &value = *owner;
  owner.reset();
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(value = 1, "AddressSanitizer: heap-use-after-free");
}

TEST(SanitizeRuntimeTest, StopsOnSignedOverflow) {
  volatile int value = std::numeric_limits<int>::max();
  // gtest's EXPECT_DEATH expands to an unbraced if.
  // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
  EXPECT_DEATH(value = value + 1, "runtime error: signed integer overflow");
}

}  // namespace
