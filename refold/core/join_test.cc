// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/join.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// An object of any size, whose bytes nobody reads.
class SizeOnly : public Bytes {
 public:
  explicit SizeOnly(uint64_t size) : size_(size) {}
  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t /*offset*/,
                      std::span<uint8_t> /*out*/) const override {
    return absl::UnimplementedError("only a size");
  }

 private:
  uint64_t size_;
};

std::vector<std::unique_ptr<const Bytes>> Each(
    const std::vector<std::string_view> &contents) {
  std::vector<std::unique_ptr<const Bytes>> parts;
  for (std::string_view content : contents) {
    parts.push_back(InMemory(content));
  }
  return parts;
}

TEST(JoinTest, ReadsEveryRangeAcrossPartsAndEmptyOnes) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> joined,
                       Join(Each({"", "ab", "", "", "c", "defg", ""})));
  constexpr std::string_view kWhole = "abcdefg";
  EXPECT_EQ(joined->size(), kWhole.size());
  for (size_t offset = 0; offset <= kWhole.size(); ++offset) {
    for (size_t count = 0; count <= kWhole.size() - offset; ++count) {
      EXPECT_THAT(ReadText(*joined, offset, count),
                  IsOkAndHolds(kWhole.substr(offset, count)))
          << count << " bytes at " << offset;
    }
  }
  EXPECT_THAT(ReadText(*joined, kWhole.size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(JoinTest, NoPartsAreAnEmptyObject) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> joined,
                       Join(std::vector<std::unique_ptr<const Bytes>>()));
  EXPECT_THAT(ReadAll(*joined), IsOkAndHolds(""));
}

TEST(JoinTest, AFailedPartFailsOnlyTheReadsThatNeedIt) {
  std::vector<std::unique_ptr<const Bytes>> parts;
  parts.push_back(InMemory("ab"));
  parts.push_back(std::make_unique<MemoryBytes>("cd", 0));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> joined,
                       Join(std::move(parts)));
  EXPECT_THAT(ReadText(*joined, 1, 2),
              StatusIs(absl::StatusCode::kUnavailable));
  EXPECT_THAT(ReadText(*joined, 0, 2), IsOkAndHolds("ab"));
}

TEST(JoinTest, AnEmptyPartIsNeverRead) {
  std::vector<std::unique_ptr<const Bytes>> parts;
  parts.push_back(InMemory("ab"));
  parts.push_back(std::make_unique<SizeOnly>(0));
  parts.push_back(InMemory("cd"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> joined,
                       Join(std::move(parts)));
  EXPECT_THAT(ReadAll(*joined), IsOkAndHolds("abcd"));
}

TEST(JoinTest, RefusesPartsThatAreTooLongTogether) {
  const SizeOnly longest(std::numeric_limits<uint64_t>::max());
  EXPECT_THAT(Join(std::array<const Bytes *, 2>{&longest, InMemory("a").get()}),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(Join(std::array<const Bytes *, 2>{&longest, InMemory("").get()}),
              absl_testing::IsOk());
}

}  // namespace
}  // namespace refold
