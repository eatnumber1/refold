// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adx_find.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/adx_model.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/test_sounds.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr size_t kHead = kTestAdxHeaderBytes;
// What FFmpeg uses for this rate, and a frequency of 500 Hz.
constexpr AdxFormat kOne = {.channels = 1, .last = 7334, .before = -3283};
constexpr AdxFormat kTwo = {.channels = 2, .last = 7334, .before = -3283};

absl::StatusOr<std::vector<AdxSound>> Find(std::string_view bytes) {
  return FindAdx(*InMemory(bytes));
}

TEST(AdxFindTest, SoundIsFoundWhereverItIs) {
  ASSERT_OK_AND_ASSIGN(std::string one, ReadTestAdx(1));
  ASSERT_OK_AND_ASSIGN(std::string two, ReadTestAdx(2));
  // Its header counts the end as one more frame.
  size_t one_size = one.size() - kHead;
  size_t two_size = two.size() - kHead - kTestAdxEndBytes;
  for (size_t before : {size_t{0}, size_t{1}, (size_t{1} << 20) - 17,
                        (size_t{1} << 20) - 1, size_t{1} << 20}) {
    // The byte that a header begins with says nothing alone.
    std::string file = absl::StrCat(std::string(before, '\x80'), one, two);
    EXPECT_THAT(Find(file), IsOkAndHolds(ElementsAre(
                                AdxSound{.offset = before + kHead,
                                         .size = one_size,
                                         .format = kOne},
                                AdxSound{.offset = before + one.size() + kHead,
                                         .size = two_size,
                                         .format = kTwo})))
        << before;
  }
}

TEST(AdxFindTest, OfACutFileTheWholeFramesAreFound) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadTestAdx(2));
  EXPECT_THAT(Find(file.substr(0, kHead + 100)),
              IsOkAndHolds(ElementsAre(
                  AdxSound{.offset = kHead, .size = 72, .format = kTwo})));
  for (size_t size : {size_t{0}, size_t{17}, kHead - 1, kHead, kHead + 35}) {
    EXPECT_THAT(Find(file.substr(0, size)), IsOkAndHolds(IsEmpty())) << size;
  }
}

TEST(AdxFindTest, OtherHeadersAreNoSound) {
  ASSERT_OK_AND_ASSIGN(std::string file, ReadTestAdx(1));
  struct Change {
    size_t at;
    char to;
  };
  // Where the frames begin, the encoding, the size of a frame, that of a
  // number, how many channels, the rate, the frequency, and the mark.
  for (Change change :
       {Change{1, 1}, Change{3, 1}, Change{4, 4}, Change{5, 17}, Change{6, 8},
        Change{7, 0}, Change{7, 3}, Change{16, '\x7F'}, Change{31, 'C'}}) {
    std::string other = file;
    other[change.at] = change.to;
    EXPECT_THAT(Find(other), IsOkAndHolds(IsEmpty())) << change.at;
  }
  std::string no_rate = file;
  no_rate.replace(8, 4, 4, '\0');
  EXPECT_THAT(Find(no_rate), IsOkAndHolds(IsEmpty()));
  std::string no_samples = file;
  no_samples.replace(12, 4, 4, '\0');
  EXPECT_THAT(Find(no_samples), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace refold
