// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_deep_model.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/h264_random_headers.h"
#include "refold/testonly/h264_test_slices.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Gt;
using ::testing::Le;
using ::testing::SizeIs;

// A small table is enough for small streams.
constexpr uint32_t kTableBits = 18;

template <class Float>
std::vector<uint8_t> Pack(const std::vector<H264TestSlice> &slices) {
  DeepCoder<Float> coder(kTableBits);
  H264DeepModel<Float> model(coder);
  for (const H264TestSlice &test : slices) {
    H264BitsIn bits(test.data);
    H264Syntax in(bits, test.slice.header);
    EXPECT_TRUE(H264DeepModel<Float>::Knows(test.slice));
    model.Begin(test.slice);
    EXPECT_TRUE(H264Walk(test.slice, in, model).Run());
  }
  return coder.Finish();
}

// What comes out of `packed` with nothing but the headers of `slices`. Of a
// damaged one some slices may stop early.
template <class Float>
std::vector<std::vector<uint8_t>> Unpack(
    std::span<const uint8_t> packed, const std::vector<H264TestSlice> &slices) {
  DeepCoder<Float> coder(packed, kTableBits);
  H264DeepModel<Float> model(coder);
  std::vector<std::vector<uint8_t>> all;
  for (const H264TestSlice &test : slices) {
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H264Syntax out(bits, test.slice.header);
    model.Begin(test.slice);
    H264Walk(test.slice, model, out).Run();
    all.push_back(std::move(written));
  }
  return all;
}

std::vector<std::vector<uint8_t>> DataOf(
    const std::vector<H264TestSlice> &slices) {
  std::vector<std::vector<uint8_t>> all;
  for (const H264TestSlice &test : slices) all.push_back(test.data);
  return all;
}

class H264DeepModelStreamTest
    : public ::testing::TestWithParam<std::pair<std::string, size_t>> {
  void SetUp() override { ASSERT_TRUE(HasExactFloats()); }
};

// How many bytes each becomes shows that the model foresees what it should.
TEST_P(H264DeepModelStreamTest, GivesEachSliceBackInLess) {
  const auto &[name, most] = GetParam();
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
  std::vector<H264TestSlice> slices = H264TestSlicesOf(stream);
  ASSERT_THAT(slices, SizeIs(Gt(29U)));
  std::vector<uint8_t> packed = Pack<ExactFloat>(slices);
  EXPECT_THAT(packed.size(), Le(most));
  EXPECT_TRUE(Unpack<ExactFloat>(packed, slices) == DataOf(slices));
}

INSTANTIATE_TEST_SUITE_P(
    Streams, H264DeepModelStreamTest,
    ::testing::Values(std::pair("cautious", 20'499),
                      std::pair("chroma_422", 37'084),
                      std::pair("fake_interlaced", 22'302),
                      std::pair("fine", 165'714), std::pair("high", 21'455),
                      std::pair("intra", 16'882), std::pair("main", 15'639),
                      std::pair("mono", 18'266), std::pair("open", 32'113),
                      std::pair("scaled", 38'033), std::pair("slices", 42'989),
                      std::pair("temporal", 28'781),
                      std::pair("ten_bits", 69'516)),
    [](const auto &test) { return test.param.first; });

// Slices of random elements, some of them the largest that there are, whose
// headers are random too.
std::vector<H264TestSlice> WildSlices(uint32_t seed, size_t count) {
  std::mt19937 random(seed);
  H264RandomHeaders headers(random);
  std::vector<H264TestSlice> slices;
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  for (size_t i = 0; i < count; ++i) {
    headers.Change(slice);
    H264TestSlice test = {.slice = slice, .data = {}};
    size_t size = size_t{slice.sequence.width} * slice.sequence.height;
    size_t left = 1 + random() % (size - slice.header.first_macroblock);
    H264RandomElements in(slice, left, /*are_wild=*/true, random);
    H264BitsOut bits(test.data);
    H264Syntax out(bits, slice.header);
    EXPECT_TRUE(H264Walk(slice, in, out).Run());
    slices.push_back(std::move(test));
  }
  return slices;
}

class H264DeepModelWildTest : public ::testing::TestWithParam<uint32_t> {
  void SetUp() override { ASSERT_TRUE(HasExactFloats()); }
};

TEST_P(H264DeepModelWildTest, GivesBackWhatNoEncoderWouldMake) {
  std::vector<H264TestSlice> slices = WildSlices(GetParam(), 200);
  EXPECT_TRUE(Unpack<ExactFloat>(Pack<ExactFloat>(slices), slices) ==
              DataOf(slices));
}

INSTANTIATE_TEST_SUITE_P(Seeds, H264DeepModelWildTest,
                         ::testing::Range(0U, 24U));

class H264DeepModelTest : public ::testing::Test {
  void SetUp() override { ASSERT_TRUE(HasExactFloats()); }
};

// A slice may be lost, or stand elsewhere than it should.
TEST_F(H264DeepModelTest, GivesBackSlicesInAnyOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("slices"));
  std::vector<H264TestSlice> slices = H264TestSlicesOf(stream);
  std::ranges::shuffle(slices, std::mt19937(1));
  EXPECT_TRUE(Unpack<ExactFloat>(Pack<ExactFloat>(slices), slices) ==
              DataOf(slices));
}

// What one writes the other reads.
TEST_F(H264DeepModelTest, WritesTheSameWithFloatsOfItsOwn) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  std::vector<H264TestSlice> slices = H264TestSlicesOf(stream);
  slices.resize(6);
  std::vector<uint8_t> packed = Pack<ExactFloat>(slices);
  EXPECT_TRUE(Pack<SoftFloat>(slices) == packed);
  EXPECT_TRUE(Unpack<SoftFloat>(packed, slices) == DataOf(slices));

  slices = WildSlices(1, 40);
  packed = Pack<ExactFloat>(slices);
  EXPECT_TRUE(Pack<SoftFloat>(slices) == packed);
}

// Of a damaged record the walk may take what is still a slice, but nothing may
// be read or written where it should not be.
TEST_F(H264DeepModelTest, SurvivesDamage) {
  std::mt19937 random(1);
  size_t differ = 0;
  for (uint32_t round = 0; round < 300; ++round) {
    std::vector<H264TestSlice> slices = WildSlices(round, 20);
    std::vector<uint8_t> damaged = Pack<ExactFloat>(slices);
    if (round % 3 == 0) {
      damaged.resize(random() % damaged.size());
    } else if (round % 3 == 1) {
      damaged[random() % damaged.size()] ^=
          static_cast<uint8_t>(1U << random() % 8);
    } else {
      for (uint8_t &byte : damaged) byte = static_cast<uint8_t>(random());
    }
    if (Unpack<ExactFloat>(damaged, slices) != DataOf(slices)) ++differ;
  }
  EXPECT_THAT(differ, Gt(290U));
}

// The decoder makes a picture of what is read, so that has to be a type even if
// the walk would stop at another one.
class ReadsTypes : public H264DeepModel<ExactFloat> {
 public:
  ReadsTypes(DeepCoder<ExactFloat> &coder, H264SliceType type)
      : H264DeepModel(coder), most_(type == H264SliceType::kB ? 12 : 3) {}
  uint8_t QuarterType(const H264Place &place, uint8_t value) {
    value = H264DeepModel::QuarterType(place, value);
    EXPECT_THAT(value, Le(most_));
    ++count_;
    return value;
  }
  size_t count() const { return count_; }

 private:
  uint8_t most_;
  size_t count_ = 0;
};

TEST_F(H264DeepModelTest, ReadsOnlyTypesThatThereAre) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  slice.sequence.width = 3;
  slice.sequence.height = 3;
  slice.header.references = {1, 1};
  for (H264SliceType type : {H264SliceType::kP, H264SliceType::kB}) {
    slice.header.type = type;
    slice.header.context_table = 1;
    size_t count = 0;
    for (int round = 0; round < 2000; ++round) {
      std::vector<uint8_t> bytes(200);
      for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
      DeepCoder<ExactFloat> coder(bytes, 10);
      ReadsTypes model(coder, type);
      std::vector<uint8_t> written;
      H264BitsOut bits(written);
      H264Syntax out(bits, slice.header);
      model.Begin(slice);
      H264Walk(slice, model, out).Run();
      count += model.count();
    }
    EXPECT_THAT(count, Gt(100U));
  }
}

// Stored data depends on these. If they differ, the format needs a new version,
// and the old model stays.
TEST_F(H264DeepModelTest, WritesTheSameBytesForGood) {
  std::vector<uint8_t> packed = Pack<ExactFloat>(WildSlices(7, 200));
  EXPECT_THAT(packed, SizeIs(26'368U));
  // The end shows what came before.
  packed.erase(packed.begin(), packed.end() - 32);
  EXPECT_THAT(
      absl::BytesToHexString(std::string(packed.begin(), packed.end())),
      Eq("e0f87ab13ac3f5f6833b67455b750fc67545ce7ec4adcbf45f10e2ca39938f63"));
}

}  // namespace
}  // namespace refold
