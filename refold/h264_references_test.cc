// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the pictures of refold/h264_pictures_test.cc do not show, as streams
// that follow the standard hardly depend on it: worked out by hand.
#include "refold/h264_references.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"

namespace refold {
namespace {

using ::testing::ElementsAre;

class H264ReferencesTest : public ::testing::Test {
 protected:
  H264ReferencesTest() {
    slice_.sequence.most_references = 4;
    slice_.header.is_reference = true;
    slice_.header.type = H264SliceType::kP;
    slice_.header.references = {4, 4};
  }

  // Makes the next picture, and gives its order before it resets anything.
  int32_t Add(uint32_t number) {
    slice_.header.frame_number = number;
    slice_.header.idr.reset();
    if (frames_ == 0) slice_.header.idr = 0;
    last_ = &pictures_.emplace_back();
    last_->number = ++frames_;
    references_.Begin(slice_, *last_);
    int32_t order = last_->order;
    references_.End(slice_, *last_);
    return order;
  }

  // H264Frame::number of the first list's that are given, 0 for one that is
  // left out.
  std::vector<uint64_t> List(uint32_t number) {
    slice_.header.frame_number = number;
    slice_.header.idr.reset();
    H264Frame frame;
    H264References now = references_;
    now.Begin(slice_, frame);
    std::vector<uint64_t> numbers;
    auto lists = now.Lists(slice_, frame.order);
    for (const H264Reference &one : lists[0]) {
      numbers.push_back(one.frame == nullptr ? 0 : one.frame->number);
    }
    return numbers;
  }

  H264ParameterSets::Slice slice_;
  H264References references_;
  uint64_t frames_ = 0;
  // All of them, in places that stay.
  std::deque<H264Frame> pictures_;
  H264Frame *last_ = nullptr;
};

// 8.2.5.2: they are in the lists of P, and push out the oldest.
TEST_F(H264ReferencesTest, HasRoomForPicturesThatWereLeftOut) {
  Add(0);
  Add(1);
  Add(2);
  EXPECT_THAT(List(3), ElementsAre(3, 2, 1, 0));
  EXPECT_THAT(List(5), ElementsAre(0, 0, 3, 2));
  EXPECT_THAT(List(1), ElementsAre(0, 0, 0, 0));
}

// The next picture may have left some out, for which there is nothing.
TEST_F(H264ReferencesTest, GivesThePicturesThatAreKept) {
  auto numbers = [&] {
    std::vector<uint64_t> all;
    for (const auto &frame : references_.frames()) all.push_back(frame->number);
    return all;
  };
  EXPECT_THAT(numbers(), ElementsAre());
  Add(0);
  Add(1);
  EXPECT_THAT(numbers(), ElementsAre(1, 2));
  Add(3);
  EXPECT_THAT(numbers(), ElementsAre(1, 2, 3));
  Add(5);
  EXPECT_THAT(numbers(), ElementsAre(3, 4));
}

// 7.4.3: they are counted from the last picture that was kept, also after one
// that was not. FFmpeg counts from the latter, so no stream shows this.
TEST_F(H264ReferencesTest, CountsPicturesThatWereLeftOutFromTheLastKeptOne) {
  Add(0);
  Add(1);
  slice_.header.is_reference = false;
  Add(2);
  EXPECT_THAT(List(2), ElementsAre(2, 1, 0, 0));
  EXPECT_THAT(List(4), ElementsAre(0, 0, 2, 1));
}

// 8.2.1.1: the order counts on from that of the top field, once that of the
// lower one has become 0.
TEST_F(H264ReferencesTest, CountsOnAfterAReset) {
  slice_.sequence.order_bits = 4;
  Add(0);
  slice_.header.order = 8;
  slice_.header.order_deltas = {0, -7};
  slice_.header.markings = {{.operation = 5}};
  EXPECT_EQ(Add(3), 1);
  EXPECT_EQ(last_->order, 0);
  slice_.header.markings.reset();
  slice_.header.order_deltas = {0, 0};
  // The top one's is 7 then. 14 is 7 more, but 14 more than 0 would be too far
  // up and mean 2 less.
  slice_.header.order = 14;
  EXPECT_EQ(Add(1), 14);
  // And no picture was left out.
  EXPECT_THAT(List(2), ElementsAre(3, 2, 0, 0));
}

// 8.2.5.4: a number for long that another picture had is taken from it, and an
// IDR picture may have one from the start.
TEST_F(H264ReferencesTest, GivesALongTermNumberToOnePicture) {
  slice_.header.is_long_term = true;
  Add(0);
  Add(1);
  EXPECT_THAT(List(2), ElementsAre(2, 1, 0, 0));
  slice_.header.markings = {{.operation = 3, .number = 0, .second = 0}};
  Add(2);
  EXPECT_THAT(List(3), ElementsAre(3, 2, 0, 0));
}

// 8.2.1.2 and 8.2.1.3: the frame numbers count on from 0.
TEST_F(H264ReferencesTest, CountsFramesFromAReset) {
  slice_.sequence.order_type = 1;
  slice_.sequence.order_offsets = {8, 14, 6};
  EXPECT_EQ(Add(0), 0);
  EXPECT_EQ(Add(1), 8);
  EXPECT_EQ(Add(15), 5 * 28);
  // 16 frames so far: five times round and one.
  EXPECT_EQ(Add(0), 5 * 28 + 8);
  slice_.header.markings = {{.operation = 5}};
  EXPECT_EQ(Add(1), 5 * 28 + 8 + 14);
  EXPECT_EQ(last_->order, 0);
  slice_.header.markings.reset();
  EXPECT_EQ(Add(1), 8);
  EXPECT_EQ(Add(2), 22);
}

}  // namespace
}  // namespace refold
