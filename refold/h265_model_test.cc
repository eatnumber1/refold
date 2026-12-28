// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_model.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/mixing_coder.h"
#include "refold/testonly/h265_random_elements.h"
#include "refold/testonly/h265_random_slices.h"
#include "refold/testonly/h265_test_slices.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::SizeIs;

std::vector<uint8_t> Pack(const std::vector<H265TestSlice> &slices) {
  MixingCoder coder;
  H265Model model(coder);
  H265KeptContexts kept;
  for (const H265TestSlice &test : slices) {
    H264BitsIn bits(test.data());
    H265Syntax in(bits, kept, test.slice.header);
    EXPECT_TRUE(model.Begin(test.slice));
    EXPECT_TRUE(H265Walk(test.slice, model.picture(), in, model).Run());
  }
  return coder.Finish();
}

// Expects that they come out of `packed`, with nothing but their headers.
void ExpectUnpacks(std::span<const uint8_t> packed,
                   const std::vector<H265TestSlice> &slices) {
  MixingCoder coder(packed);
  H265Model model(coder);
  H265KeptContexts kept;
  for (const H265TestSlice &test : slices) {
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H265Syntax out(bits, kept, test.slice.header);
    ASSERT_TRUE(model.Begin(test.slice));
    ASSERT_TRUE(H265Walk(test.slice, model.picture(), model, out).Run());
    ASSERT_TRUE(std::ranges::equal(written, test.data()));
  }
}

absl::StatusOr<std::vector<H265TestSlice>> SlicesOf(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream,
                   ReadTestVideo(absl::StrCat("h265_", name, ".265")));
  return H265TestSlicesOf(stream);
}

class H265ModelStreamTest : public ::testing::TestWithParam<std::string> {};

TEST_P(H265ModelStreamTest, GivesEachSliceBackInLess) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf(GetParam()));
  ASSERT_THAT(slices, SizeIs(Ge(30U)));
  std::vector<uint8_t> packed = Pack(slices);
  size_t size = 0;
  for (const H265TestSlice &test : slices) size += test.data().size();
  EXPECT_THAT(packed.size(), Lt(size * 97 / 100));
  ExpectUnpacks(packed, slices);
}

INSTANTIATE_TEST_SUITE_P(Streams, H265ModelStreamTest,
                         ::testing::Values("cautious", "chroma_422",
                                           "chroma_444", "fine", "lossless",
                                           "mono", "slices", "slow", "usual"),
                         [](const auto &test) { return test.param; });

class H265ModelRandomTest : public ::testing::TestWithParam<std::string> {};

// These have segments that depend on others.
TEST_P(H265ModelRandomTest, GivesEachSliceBack) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf(GetParam()));
  ExpectUnpacks(Pack(slices), slices);
}

INSTANTIATE_TEST_SUITE_P(Streams, H265ModelRandomTest,
                         ::testing::Values("full", "plain", "tiles",
                                           "wavefronts", "wide"),
                         [](const auto &test) { return test.param; });

// Pictures of random elements, some of them the largest that there are. Some
// pictures are of another size or kind than the last.
std::vector<H265TestSlice> WildSlices(std::mt19937 &random, size_t pictures) {
  std::vector<H265TestSlice> slices;
  H265ParameterSets::Slice slice;
  for (size_t i = 0; i < pictures; ++i) {
    H265ParameterSets::Slice other = H265AnySlice(random);
    if (i % 4 == 0) {
      slice = std::move(other);
    } else {
      // Its sets may not know what the header of the other has.
      slice.header.quantizer = other.header.quantizer;
    }
    slice.header.order = static_cast<int32_t>(random() % 20);
    slice.header.temporal = random() % 3;
    H265TestSlice test = {.slice = slice, .unit = {}, .payload = {}};
    H265Picture picture;
    EXPECT_TRUE(picture.Begin(slice));
    H265KeptContexts kept;
    H265RandomElements in(slice, picture.trees(), /*are_wild=*/true, random);
    H264BitsOut bits(test.payload);
    H265Syntax out(bits, kept, slice.header);
    EXPECT_TRUE(H265Walk(slice, picture, in, out).Run());
    slices.push_back(std::move(test));
  }
  return slices;
}

TEST(H265ModelTest, GivesBackWhatNoEncoderWouldMake) {
  std::mt19937 random(1);
  for (int round = 0; round < 10; ++round) {
    std::vector<H265TestSlice> slices = WildSlices(random, 40);
    ExpectUnpacks(Pack(slices), slices);
  }
}

// A slice may be lost, or stand elsewhere than it should.
TEST(H265ModelTest, GivesBackSlicesInAnyOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("slices"));
  std::ranges::shuffle(slices, std::mt19937(1));
  ExpectUnpacks(Pack(slices), slices);
}

TEST(H265ModelTest, BeginsNoSliceWithoutTheOneItDependsOn) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("tiles"));
  auto dependent = std::ranges::find_if(slices, [](const H265TestSlice &test) {
    return test.slice.header.is_dependent;
  });
  ASSERT_TRUE(dependent != slices.end());
  MixingCoder coder;
  H265Model model(coder);
  EXPECT_FALSE(model.Begin(dependent->slice));
}

// Of a damaged record the walk may take what is still a slice, but nothing may
// be read or written where it should not be.
TEST(H265ModelTest, SurvivesDamage) {
  std::mt19937 random(1);
  std::vector<H265TestSlice> slices = WildSlices(random, 8);
  const std::vector<uint8_t> packed = Pack(slices);
  size_t differ = 0;
  for (int round = 0; round < 300; ++round) {
    std::vector<uint8_t> damaged = packed;
    if (round % 3 == 0) {
      damaged.resize(random() % damaged.size());
    } else if (round % 3 == 1) {
      damaged[random() % damaged.size()] ^=
          static_cast<uint8_t>(1U << random() % 8);
    } else {
      for (uint8_t &byte : damaged) byte = static_cast<uint8_t>(random());
    }
    MixingCoder coder(damaged);
    H265Model model(coder);
    H265KeptContexts kept;
    bool is_same = true;
    for (const H265TestSlice &test : slices) {
      std::vector<uint8_t> written;
      H264BitsOut bits(written);
      H265Syntax out(bits, kept, test.slice.header);
      EXPECT_TRUE(model.Begin(test.slice));
      is_same &= H265Walk(test.slice, model.picture(), model, out).Run() &&
                 written == test.payload;
    }
    if (!is_same) ++differ;
  }
  EXPECT_THAT(differ, Gt(290U));
}

// Stored data depends on these. If they differ, the format needs a new version,
// and the old model stays.
TEST(H265ModelTest, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  std::vector<uint8_t> packed = Pack(WildSlices(random, 60));
  EXPECT_THAT(packed, SizeIs(164705));
  // The end shows what came before.
  packed.erase(packed.begin(), packed.end() - 32);
  EXPECT_THAT(
      absl::BytesToHexString(std::string(packed.begin(), packed.end())),
      Eq("8a383588046a0426f9951a380418f8c734ee0c93d1149f906e256b0115ebc4ee"));
}

}  // namespace
}  // namespace refold
