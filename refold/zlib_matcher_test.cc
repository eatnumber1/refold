// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zlib_matcher.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/test_archives.h"
#include "zlib.h"

namespace refold {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

class StringSource : public ByteSource {
 public:
  explicit StringSource(std::string bytes) : bytes_(std::move(bytes)) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    std::span<const uint8_t> rest = bedrock::BlobOf(bytes_).subspan(position_);
    size_t count = std::min({out.size(), rest.size(), size_t{1000}});
    std::ranges::copy(rest.first(count), out.begin());
    position_ += count;
    return count;
  }

 private:
  std::string bytes_;
  size_t position_ = 0;
};

absl::StatusOr<ZlibMatch> Match(std::string_view data, std::string packed,
                                uint64_t limit = uint64_t{1} << 30) {
  ASSIGN_OR_RETURN(
      std::unique_ptr<ZlibMatcher> matcher,
      ZlibMatcher::Create(std::make_unique<StringSource>(std::move(packed)),
                          limit));
  while (!data.empty()) {
    size_t count = std::min<size_t>(data.size(), 70'000);
    RETURN_IF_ERROR(matcher->Update(bedrock::BlobOf(data.substr(0, count))));
    data.remove_prefix(count);
  }
  return matcher->Finish();
}

TEST(ZlibMatcherTest, FindsTheSettingsThatMadeTheStream) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       bedrock::ReadFileToString(TestFilePath("text.txt")));
  for (int memory : {8, 9}) {
    for (int level = 1; level <= 9; ++level) {
      std::string packed = ZlibDeflate(text, level, memory);
      ASSERT_OK_AND_ASSIGN(ZlibMatch match, Match(text, packed));
      ZlibSettings settings = {.level = level, .memory = memory};
      EXPECT_THAT(match.settings, Contains(settings));
      // Neighbours may make the same, but not all of them do.
      EXPECT_LT(match.settings.size(), 9);
      EXPECT_EQ(match.longest_prefix, packed.size());
      EXPECT_TRUE(match.is_complete);
    }
  }
}

TEST(ZlibMatcherTest, AShortStreamIsTheSameFromAll) {
  EXPECT_THAT(Match("", ZlibDeflate("", 6))->settings, SizeIs(18));
  EXPECT_THAT(Match("abc", ZlibDeflate("abc", 6))->settings, SizeIs(18));
}

TEST(ZlibMatcherTest, AnyOtherByteIsADifference) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       bedrock::ReadFileToString(TestFilePath("text.txt")));
  std::string packed = ZlibDeflate(text, 9);
  std::string other = packed;
  other[100'000] = static_cast<char>(other[100'000] ^ 1);
  ASSERT_OK_AND_ASSIGN(ZlibMatch match, Match(text, other));
  EXPECT_THAT(match.settings, IsEmpty());
  EXPECT_EQ(match.longest_prefix, 100'000);
  EXPECT_TRUE(match.is_complete);
  EXPECT_THAT(Match(text, packed + "x")->settings, IsEmpty());
  EXPECT_THAT(Match(text, packed.substr(0, packed.size() - 1))->settings,
              IsEmpty());
  EXPECT_THAT(Match(text, ZlibDeflate(text, 9, 8, Z_FILTERED))->settings,
              IsEmpty());
}

TEST(ZlibMatcherTest, StopsAtTheLimit) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       bedrock::ReadFileToString(TestFilePath("text.txt")));
  std::string packed = ZlibDeflate(text, 1);
  // A difference that is beyond what is compared.
  packed.back() = static_cast<char>(packed.back() ^ 1);
  ASSERT_OK_AND_ASSIGN(ZlibMatch match, Match(text, packed, 300'000));
  EXPECT_FALSE(match.is_complete);
  EXPECT_THAT(match.settings,
              ElementsAre(ZlibSettings{.level = 1, .memory = 8}));
  EXPECT_LT(match.longest_prefix, packed.size());
  // Of a stream as long as the limit nothing is left out.
  EXPECT_TRUE(Match(text, ZlibDeflate(text, 1), text.size())->is_complete);
}

}  // namespace
}  // namespace refold
