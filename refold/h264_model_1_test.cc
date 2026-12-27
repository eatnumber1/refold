// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_model_1.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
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
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder_1.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/test_videos.h"

namespace refold::version_1 {
namespace {

using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::SizeIs;

struct TestSlice {
  H264ParameterSets::Slice slice;
  // What comes after the header.
  std::vector<uint8_t> data;
};

std::vector<TestSlice> SlicesOf(std::span<const uint8_t> stream) {
  H264ParameterSets sets;
  std::vector<TestSlice> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
    uint32_t type = unit[0] & 31U;
    sets.Read(type, payload);
    if (type != 1 && type != 5) continue;
    std::optional<H264ParameterSets::Slice> slice =
        sets.ReadSlice(type, unit[0] >> 5 & 3U, payload);
    if (!slice.has_value()) {
      ADD_FAILURE() << "a slice whose header cannot be read";
      continue;
    }
    std::span<const uint8_t> data =
        std::span(payload).subspan((slice->header.data_bit + 7) / 8);
    slices.push_back({.slice = *slice, .data = {data.begin(), data.end()}});
  }
  return slices;
}

std::vector<uint8_t> Pack(const std::vector<TestSlice> &slices) {
  MixingCoder coder;
  H264Model model(coder);
  for (const TestSlice &test : slices) {
    H264BitsIn bits(test.data);
    H264Syntax in(bits, test.slice.header);
    model.Begin(test.slice);
    EXPECT_TRUE(H264Walk(test.slice, in, model).Run());
  }
  return coder.Finish();
}

// Expects that they come out of `packed`, with nothing but their headers.
void ExpectUnpacks(std::span<const uint8_t> packed,
                   const std::vector<TestSlice> &slices) {
  MixingCoder coder(packed);
  H264Model model(coder);
  for (const TestSlice &test : slices) {
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H264Syntax out(bits, test.slice.header);
    model.Begin(test.slice);
    ASSERT_TRUE(H264Walk(test.slice, model, out).Run());
    ASSERT_TRUE(written == test.data);
  }
}

class H264Model1StreamTest : public ::testing::TestWithParam<std::string> {};

TEST_P(H264Model1StreamTest, GivesEachSliceBackInLess) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  std::vector<TestSlice> slices = SlicesOf(stream);
  ASSERT_THAT(slices, SizeIs(Gt(29U)));
  std::vector<uint8_t> packed = Pack(slices);
  size_t size = 0;
  for (const TestSlice &test : slices) size += test.data.size();
  EXPECT_THAT(packed.size(), Lt(size * 9 / 10));
  ExpectUnpacks(packed, slices);
}

INSTANTIATE_TEST_SUITE_P(Streams, H264Model1StreamTest,
                         ::testing::Values("high", "intra", "main", "fine",
                                           "slices", "temporal", "ten_bits",
                                           "chroma_422", "mono"),
                         [](const auto &test) { return test.param; });

// Pictures of random elements, some of them the largest that there are, in one
// or two slices each. Some pictures are of another size or kind than the last.
std::vector<TestSlice> WildSlices(std::mt19937 &random, size_t pictures) {
  std::vector<TestSlice> slices;
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  slice.parameters.has_8x8 = true;
  auto below = [&](uint32_t end) {
    return static_cast<uint32_t>(random() % end);
  };
  for (size_t i = 0; i < pictures; ++i) {
    if (i % 4 == 0) {
      slice.sequence.width = 1 + below(7);
      slice.sequence.height = 1 + below(7);
      slice.sequence.has_fields = below(2) == 0;
      slice.sequence.chroma = below(3);
      slice.sequence.luma_bits = 8 + below(3);
      slice.sequence.direct_8x8 = below(2) == 0;
    }
    H264SliceHeader &header = slice.header;
    header.type = std::array{H264SliceType::kI, H264SliceType::kP,
                             H264SliceType::kB}[below(3)];
    header.context_table = header.type == H264SliceType::kI ? 0 : 1 + below(3);
    uint32_t references = 1 + below(32);
    header.references = {references, references};
    header.quantizer = static_cast<int32_t>(below(52));
    size_t macroblocks = size_t{slice.sequence.width} * slice.sequence.height *
                         (slice.sequence.has_fields ? 2 : 1);
    size_t first = below(static_cast<uint32_t>(macroblocks));
    for (size_t begin : {size_t{0}, first}) {
      size_t end = begin == 0 && first != 0 ? first : macroblocks;
      header.first_macroblock = static_cast<uint32_t>(begin);
      TestSlice test = {.slice = slice, .data = {}};
      H264RandomElements in(slice, end - begin, /*are_wild=*/true, random);
      H264BitsOut bits(test.data);
      H264Syntax out(bits, header);
      EXPECT_TRUE(H264Walk(slice, in, out).Run());
      slices.push_back(std::move(test));
      if (end == macroblocks) break;
    }
  }
  return slices;
}

TEST(H264Model1Test, GivesBackWhatNoEncoderWouldMake) {
  std::mt19937 random(1);
  for (int round = 0; round < 10; ++round) {
    std::vector<TestSlice> slices = WildSlices(random, 40);
    ExpectUnpacks(Pack(slices), slices);
  }
}

// A slice may be lost, or stand elsewhere than it should.
TEST(H264Model1Test, GivesBackSlicesInAnyOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("slices"));
  std::vector<TestSlice> slices = SlicesOf(stream);
  std::ranges::shuffle(slices, std::mt19937(1));
  ExpectUnpacks(Pack(slices), slices);
}

// Of a damaged record the walk may take what is still a slice, but nothing may
// be read or written where it should not be.
TEST(H264Model1Test, SurvivesDamage) {
  std::mt19937 random(1);
  std::vector<TestSlice> slices = WildSlices(random, 8);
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
    H264Model model(coder);
    bool is_same = true;
    for (const TestSlice &test : slices) {
      std::vector<uint8_t> written;
      H264BitsOut bits(written);
      H264Syntax out(bits, test.slice.header);
      model.Begin(test.slice);
      is_same &= H264Walk(test.slice, model, out).Run() && written == test.data;
    }
    if (!is_same) ++differ;
  }
  EXPECT_THAT(differ, Gt(290U));
}

TEST(H264Model1Test, KnowsPicturesUpToTheLargestOfLevel52) {
  H264Sequence sequence;
  sequence.width = 256;
  sequence.height = 144;
  EXPECT_TRUE(H264Model::Knows(sequence));
  sequence.height = 145;
  EXPECT_FALSE(H264Model::Knows(sequence));
  sequence.height = 72;
  sequence.has_fields = true;
  EXPECT_TRUE(H264Model::Knows(sequence));
  sequence.height = 73;
  EXPECT_FALSE(H264Model::Knows(sequence));
}

// Stored data depends on these. If they differ, the format needs a new version,
// and the old model stays.
TEST(H264Model1Test, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  std::vector<uint8_t> packed = Pack(WildSlices(random, 60));
  EXPECT_THAT(packed, SizeIs(105'574U));
  // The end shows what came before.
  packed.erase(packed.begin(), packed.end() - 32);
  EXPECT_THAT(
      absl::BytesToHexString(std::string(packed.begin(), packed.end())),
      Eq("4b33c86cca19ff3881a9ddaddbe0c29454280d7e8095db192e02c986f68d9c5c"));
}

}  // namespace
}  // namespace refold::version_1
