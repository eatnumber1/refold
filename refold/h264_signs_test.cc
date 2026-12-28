// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_signs.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_decoder.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {
namespace {

using ::testing::Each;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;

// A picture of two macroblocks. The first has the samples that it is made of,
// and the second is predicted from it, with nothing that is coded yet.
class H264SignsTest : public ::testing::Test {
 protected:
  // Begins the first block of the second macroblock. `sample` gives the first.
  template <class Sample>
  bool Begin(Sample sample) {
    slice_.sequence.width = 2;
    slice_.sequence.height = 1;
    slice_.parameters.has_cabac = true;
    slice_.header.type = H264SliceType::kI;
    slice_.header.idr = 1;
    slice_.header.quantizer = 28;
    decoder_.Begin(slice_);
    signs_.Begin(slice_);
    H264Place place = {.macroblock = 0, .now = &first_};
    first_.type = kH264Samples;
    decoder_.Type(place, 0, kH264Samples);
    std::vector<uint8_t> samples;
    for (uint32_t i = 0; i < 256; ++i)
      samples.push_back(sample(i % 16, i / 16));
    samples.resize(384, 128);
    decoder_.Samples(samples);
    decoder_.EndOfSlice(place, false);

    place = {.macroblock = 1, .now = &second_, .left = &first_};
    second_.type = kH264Intra;
    decoder_.Type(place, 0, kH264Intra);
    // Each block has the mode that is foreseen: the mean of what is beside it.
    for (uint32_t block = 0; block < 16; ++block) {
      place.block = block;
      decoder_.IntraMode(place, int8_t{-1});
    }
    decoder_.ChromaMode(place, 0, 0);
    place.block = 0;
    return signs_.BeginBlock(place, H264Block::kLuma4x4);
  }

  H264ParameterSets::Slice slice_;
  H264Macroblock first_;
  H264Macroblock second_;
  H264Decoder decoder_;
  H264Signs signs_{decoder_};
};

// The samples beside the block are lighter below, so it is likely to be so too.
TEST_F(H264SignsTest, ABlockGoesOnLikeWhatIsBesideIt) {
  ASSERT_TRUE(Begin([](uint32_t, uint32_t y) {
    return static_cast<uint8_t>(y < 2 ? 80 : 160);
  }));
  // The slowest wave down the block is dark below.
  H264Signs::Fit fit = signs_.Of(0, 1, 1);
  EXPECT_THAT(fit.left, Each(Lt(-1'000)));
  // Nothing is above it.
  EXPECT_THAT(fit.above, Each(Eq(0)));
  EXPECT_THAT(signs_.unevenness(), Gt(0));
  // One twice as large fits twice as well, up to what is cut off.
  EXPECT_NEAR(signs_.Of(0, 1, 2).left[0], 2 * fit.left[0], 1);
}

TEST_F(H264SignsTest, WhatIsKnownIsNotExpectedAgain) {
  ASSERT_TRUE(Begin([](uint32_t, uint32_t y) {
    return static_cast<uint8_t>(y < 2 ? 80 : 160);
  }));
  H264Signs::Fit before = signs_.Of(1, 1, 1);
  signs_.Learn(0, 1, -2);
  H264Signs::Fit after = signs_.Of(1, 1, 1);
  EXPECT_THAT(before.left[0], Lt(0));
  EXPECT_THAT(after.left[0], Gt(before.left[0]));
  // The waves in the other rows are others.
  H264Signs::Fit other = signs_.Of(0, 2, 1);
  signs_.Learn(0, 1, -2);
  EXPECT_THAT(signs_.Of(0, 2, 1).left, Eq(other.left));
}

TEST_F(H264SignsTest, AnEvenPictureSaysNothing) {
  ASSERT_TRUE(Begin([](uint32_t, uint32_t) { return uint8_t{100}; }));
  H264Signs::Fit fit = signs_.Of(0, 1, 1);
  EXPECT_THAT(fit.left, Each(Eq(0)));
  EXPECT_THAT(signs_.unevenness(), Eq(0));
}

}  // namespace
}  // namespace refold
