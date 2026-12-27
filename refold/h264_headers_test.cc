// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What x264 does not write, by hand: h264_slice_test.cc has the headers that it
// does.
#include "refold/h264_headers.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_slice.h"
#include "refold/testonly/h264_payloads.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;

// Of High profile up to its order type.
H264PayloadBits Sequence(uint32_t number) {
  H264PayloadBits out;
  out.Bits(100, 8).Bits(0, 8).Bits(40, 8).Unsigned(number);
  // 4:2:0 of 8 bits.
  return out.Unsigned(1).Unsigned(0).Unsigned(0).Bits(0, 1);
}

H264PayloadBits Parameters(uint32_t number, uint32_t sequence) {
  H264PayloadBits out;
  out.Unsigned(number).Unsigned(sequence);
  out.Bits(1, 1).Bits(1, 1).Unsigned(0);
  out.Unsigned(2).Unsigned(0);         // three pictures and one
  out.Bits(0, 1).Bits(1, 2);           // weights are written for B
  out.Signed(-3).Signed(0).Signed(0);  // the quantizer is 23
  return out.Bits(1, 1).Bits(0, 1).Bits(0, 1);
}

TEST(H264HeadersTest, ReadsScalingListsAndOrderDeltas) {
  H264PayloadBits sequence = Sequence(3);
  sequence.Bits(1, 1);
  // The first list ends at once, the second after two numbers, the 7th is
  // whole.
  sequence.Bits(1, 1).Signed(-8);
  sequence.Bits(1, 1).Signed(4).Signed(-12);
  sequence.Bits(0, 4);
  sequence.Bits(1, 1);
  for (int i = 0; i < 64; ++i) sequence.Signed(i % 2 == 0 ? 3 : -3);
  sequence.Bits(0, 1);
  sequence.Unsigned(2);  // frame_num has 6 bits
  sequence.Unsigned(1).Bits(0, 1).Signed(-2).Signed(1);
  sequence.Unsigned(2).Signed(5).Signed(-5);
  sequence.Unsigned(4).Bits(0, 1).Unsigned(119).Unsigned(67);
  sequence.Bits(1, 1).Bits(1, 1);
  H264ParameterSets sets;
  sets.Read(7, sequence.Payload());
  sets.Read(8, Parameters(5, 3).Payload());

  H264PayloadBits slice;
  slice.Unsigned(120).Unsigned(6).Unsigned(5).Bits(33, 6);
  slice.Signed(7).Signed(-1);  // both deltas of the order
  slice.Bits(1, 1);
  slice.Bits(1, 1).Unsigned(1).Unsigned(2);  // two pictures and three
  slice.Bits(1, 1).Unsigned(0).Unsigned(4).Unsigned(2).Unsigned(1).Unsigned(3);
  slice.Bits(0, 1);
  // The weights of five pictures: of the second all, of the last its chroma.
  slice.Unsigned(5).Unsigned(6).Bits(0, 2);
  slice.Bits(1, 1).Signed(30).Signed(1).Bits(1, 1);
  slice.Signed(1).Signed(2).Signed(3).Signed(4);
  slice.Bits(0, 5).Bits(1, 1);
  slice.Signed(1).Signed(2).Signed(3).Signed(4);
  // Two operations on what is kept.
  slice.Bits(1, 1).Unsigned(3).Unsigned(1).Unsigned(0).Unsigned(5).Unsigned(0);
  slice.Unsigned(2).Signed(-4).Unsigned(0).Signed(1).Signed(-1);
  std::optional<H264ParameterSets::Slice> read =
      sets.ReadSlice(1, 1, slice.Payload());

  ASSERT_TRUE(read.has_value());
  EXPECT_THAT(read->sequence.width, Eq(120U));
  EXPECT_THAT(read->sequence.height, Eq(68U));
  EXPECT_TRUE(read->sequence.direct_8x8);
  EXPECT_FALSE(read->parameters.has_8x8);
  EXPECT_THAT(read->header.first_macroblock, Eq(120U));
  EXPECT_THAT(read->header.picture_set, Eq(5U));
  EXPECT_THAT(read->header.frame_number, Eq(33U));
  EXPECT_THAT(read->header.type, Eq(H264SliceType::kB));
  EXPECT_THAT(read->header.references, ElementsAre(2, 3));
  EXPECT_THAT(read->header.context_table, Eq(3U));
  EXPECT_THAT(read->header.quantizer, Eq(19));
  EXPECT_THAT(read->header.data_bit, Eq(slice.size()));
}

H264PayloadBits SimpleSequence(uint32_t number, uint32_t width) {
  H264PayloadBits out = Sequence(number);
  out.Bits(0, 1).Unsigned(0).Unsigned(2).Unsigned(1).Bits(0, 1);
  return out.Unsigned(width - 1).Unsigned(9).Bits(1, 1).Bits(1, 1);
}

std::vector<uint8_t> SimpleSlice() {
  H264PayloadBits slice;
  slice.Unsigned(0).Unsigned(7).Unsigned(5).Bits(0, 4).Signed(0).Unsigned(1);
  return slice.Payload();
}

// So that no slice is read by a set that is not its own any more.
TEST(H264HeadersTest, ForgetsASetWhoseSuccessorItCannotRead) {
  H264ParameterSets sets;
  sets.Read(7, SimpleSequence(3, 20).Payload());
  sets.Read(8, Parameters(5, 3).Payload());
  EXPECT_TRUE(sets.ReadSlice(1, 0, SimpleSlice()).has_value());

  sets.Read(7, SimpleSequence(3, 2000).Payload());
  EXPECT_FALSE(sets.ReadSlice(1, 0, SimpleSlice()).has_value());
}

H264ParameterSets::Slice PlainSlice() {
  H264ParameterSets::Slice slice;
  slice.sequence.width = 20;
  slice.sequence.height = 10;
  slice.parameters.has_cabac = true;
  return slice;
}

// What is read of `slice` when it is written with its sets.
std::optional<H264ParameterSets::Slice> ReadBack(
    const H264ParameterSets::Slice &slice) {
  H264ParameterSets sets;
  sets.Read(7, SequencePayload(slice.sequence));
  sets.Read(8, ParametersPayload(slice.parameters));
  // Nothing is said of what is kept, so that one bit too many is no error.
  return sets.ReadSlice(1, 0, SliceHeader(slice, {.reference = 0}).Payload());
}

bool CanWalk(const H264ParameterSets::Slice &slice) {
  std::optional<H264ParameterSets::Slice> read = ReadBack(slice);
  return read.has_value() && CanWalkH264Slice(*read);
}

// Each differs in one thing from one that it knows.
TEST(H264HeadersTest, RefusesWhatTheWalkDoesNotKnow) {
  EXPECT_TRUE(CanWalk(PlainSlice()));

  H264ParameterSets::Slice slice = PlainSlice();
  slice.parameters.has_cabac = false;
  EXPECT_FALSE(CanWalk(slice));

  slice = PlainSlice();
  slice.sequence.chroma = 3;
  EXPECT_FALSE(CanWalk(slice));
  slice.sequence.separate_planes = true;
  EXPECT_FALSE(ReadBack(slice).has_value());

  slice = PlainSlice();
  slice.sequence.has_fields = true;
  EXPECT_TRUE(CanWalk(slice));
  slice.header.is_field = true;
  EXPECT_FALSE(CanWalk(slice));
  slice.header.is_field = false;
  slice.sequence.has_field_pairs = true;
  EXPECT_FALSE(CanWalk(slice));

  slice = PlainSlice();
  slice.parameters.has_slice_groups = true;
  EXPECT_FALSE(ReadBack(slice).has_value());

  slice = PlainSlice();
  slice.parameters.has_redundant_pictures = true;
  EXPECT_FALSE(ReadBack(slice).has_value());

  // SP and SI.
  for (uint8_t type : {uint8_t{3}, uint8_t{4}}) {
    slice = PlainSlice();
    slice.header.type = static_cast<H264SliceType>(type);
    slice.header.references = {1, 1};
    slice.header.context_table = 1;
    EXPECT_FALSE(ReadBack(slice).has_value());
  }
}

TEST(H264HeadersTest, SaysThatTheBitsEnded) {
  const std::vector<uint8_t> bytes = {0x00, 0x00, 0x01};
  H264Bits bits(bytes);
  EXPECT_THAT(bits.Unsigned(), Eq(0U));
  EXPECT_FALSE(bits.ok());

  const std::vector<uint8_t> none(20, 0);
  H264Bits zeros(none);
  EXPECT_FALSE(zeros.HasMore());
  zeros.Unsigned();
  EXPECT_FALSE(zeros.ok());
}

}  // namespace
}  // namespace refold
