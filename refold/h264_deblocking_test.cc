// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Cases that the streams of refold/h264_pictures_test.cc hardly have.
#include "refold/h264_deblocking.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_frame.h"

namespace refold {
namespace {

// Of two macroblocks beside each other, which are predicted by `left` and
// `right` and differ a little: whether the edge between them is smoothed.
bool IsSmoothed(const H264Motion &left, const H264Motion &right) {
  H264Frame frame;
  H264Plane &luma = frame.planes[0];
  luma.width = 32;
  luma.height = 16;
  for (size_t i = 0; i < 512; ++i) {
    luma.samples.push_back(i % 32 < 16 ? 100 : 104);
  }
  frame.blocks_in_row = 8;
  for (size_t i = 0; i < 32; ++i) {
    frame.motion.push_back(i % 8 < 4 ? left : right);
  }
  std::vector<uint16_t> before = luma.samples;
  std::vector<H264Edges> edges(2, {.slice = 1, .quantizer = 40});
  DeblockH264(edges, 8, 8, frame);
  return luma.samples != before;
}

// 8.7.2.1: where both vectors are for the same picture, it does not matter
// which list has which.
TEST(H264DeblockingTest, TakesTwoVectorsForOnePictureInAnyOrder) {
  H264Motion one = {.vectors = {{{.x = 8, .y = 0}, {.x = 0, .y = 4}}},
                    .references = {0, 0},
                    .pictures = {7, 7}};
  H264Motion turned = one;
  std::ranges::swap(turned.vectors[0], turned.vectors[1]);
  H264Motion other = one;
  other.vectors[0].x = 4;
  EXPECT_FALSE(IsSmoothed(one, one));
  EXPECT_FALSE(IsSmoothed(one, turned));
  EXPECT_TRUE(IsSmoothed(one, other));
}

// The picture counts, and not the list: a P slice and a B slice can meet.
TEST(H264DeblockingTest, ComparesPicturesAndNotLists) {
  H264Motion first = {.vectors = {{{.x = 8, .y = 0}, {}}},
                      .references = {0, -1},
                      .pictures = {7, 0}};
  H264Motion second = {.vectors = {{{}, {.x = 8, .y = 0}}},
                       .references = {-1, 2},
                       .pictures = {0, 7}};
  H264Motion other = second;
  other.pictures[1] = 6;
  EXPECT_FALSE(IsSmoothed(first, second));
  EXPECT_TRUE(IsSmoothed(first, other));
}

}  // namespace
}  // namespace refold
