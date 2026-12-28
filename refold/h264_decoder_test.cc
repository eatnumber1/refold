// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Another's decoder reads what the walk writes. One walk reads and writes, so a
// context that it has wrong shows in no slice that only comes back to it; and
// x264 has choices that it never makes. These slices are of random elements.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "codec_api.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_slice_data.h"
#include "refold/h264_syntax.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Optional;
using ::testing::SizeIs;

constexpr uint32_t kWidth = 11;
constexpr uint32_t kHeight = 9;

struct CloseDecoder {
  void operator()(ISVCDecoder *decoder) const {
    decoder->Uninitialize();
    WelsDestroyDecoder(decoder);
  }
};
using Decoder = std::unique_ptr<ISVCDecoder, CloseDecoder>;

Decoder OpenDecoder() {
  ISVCDecoder *decoder = nullptr;
  if (WelsCreateDecoder(&decoder) != 0) return nullptr;
  SDecodingParam parameters = {};
  parameters.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
  // An error must not be hidden.
  parameters.eEcActiveIdc = ERROR_CON_DISABLE;
  Decoder owned(decoder);
  if (decoder->Initialize(&parameters) != cmResultSuccess) return nullptr;
  return owned;
}

void AppendUnit(uint8_t header, const std::vector<uint8_t> &payload,
                std::vector<uint8_t> &stream) {
  stream.insert(stream.end(), {0, 0, 0, 1, header});
  std::vector<uint8_t> escaped = EscapeNal(payload);
  stream.insert(stream.end(), escaped.begin(), escaped.end());
}

// Whether the sequence has direct_8x8, and whether the parameters have has_8x8.
//
// Not has_8x8 alone: there OpenH264 reads transform_size_8x8_flag of B's
// macroblocks whose motion follows from others, which have none then (7.3.5).
// H264SliceTest.AsksForThe8x8TransformWhereItMayBe has that.
using Choices = std::pair<bool, bool>;

// And which of the tables of contexts P and B begin with.
class H264DecoderTest
    : public ::testing::TestWithParam<std::tuple<Choices, uint32_t>> {};

TEST_P(H264DecoderTest, ReadsWhatTheWalkWrites) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  auto [choices, table] = GetParam();
  std::tie(slice.sequence.direct_8x8, slice.parameters.has_8x8) = choices;
  slice.sequence.width = kWidth;
  slice.sequence.height = kHeight;
  slice.sequence.order_bits = 8;
  slice.parameters.has_cabac = true;
  slice.parameters.has_deblocking = true;

  Decoder decoder = OpenDecoder();
  ASSERT_TRUE(decoder != nullptr);
  std::vector<uint8_t> stream;
  AppendUnit(0x67, SequencePayload(slice.sequence), stream);
  AppendUnit(0x68, ParametersPayload(slice.parameters), stream);

  std::set<uint8_t> quarters_of_b;
  uint32_t kept = 0;
  for (uint32_t picture = 0; picture < 24; ++picture) {
    H264SliceHeader &header = slice.header;
    header.type = picture == 0                      ? H264SliceType::kI
                  : picture < 5 || picture % 4 == 0 ? H264SliceType::kP
                                                    : H264SliceType::kB;
    H264SlicePlace place = {
        .unit_type = picture == 0 ? 5U : 1U,
        .reference = header.type == H264SliceType::kB ? 0U : 1U,
        .frame_number = kept % 16,
        .order = 2 * picture};
    header.context_table = header.type == H264SliceType::kI ? 0 : table + 1;
    uint32_t pictures = std::min(kept, uint32_t{4});
    header.references = {pictures, pictures};
    // Two slices, which do not know each other's macroblocks.
    uint32_t middle = 1 + static_cast<uint32_t>(random() % 97);
    for (uint32_t part = 0; part < 2; ++part) {
      header.first_macroblock = part == 0 ? 0 : middle;
      header.quantizer = 20 + static_cast<int32_t>(random() % 12);
      std::vector<uint8_t> payload = SliceHeader(slice, place).Aligned();
      header.data_bit = payload.size() * 8;
      H264RandomElements in(
          slice, part == 0 ? middle : size_t{kWidth} * kHeight - middle,
          /*are_wild=*/false, random);
      H264BitsOut bits(payload);
      H264Syntax out(bits, header);
      ASSERT_TRUE(H264Walk(slice, in, out).Run());
      EXPECT_THAT(CheckH264Slice(slice, payload), Optional(Eq(payload.size())));
      if (header.type == H264SliceType::kB) {
        quarters_of_b.insert(in.quarter_types().begin(),
                             in.quarter_types().end());
      }
      AppendUnit(static_cast<uint8_t>(place.reference << 5 | place.unit_type),
                 payload, stream);
    }
    std::array<uint8_t *, 3> planes = {};
    SBufferInfo info = {};
    EXPECT_THAT(decoder->DecodeFrameNoDelay(stream.data(),
                                            static_cast<int>(stream.size()),
                                            planes.data(), &info),
                Eq(dsErrorFree))
        << "picture " << picture;
    stream.clear();
    if (place.reference != 0) ++kept;
  }
  EXPECT_THAT(quarters_of_b, SizeIs(13U));
}

INSTANTIATE_TEST_SUITE_P(
    Choices, H264DecoderTest,
    ::testing::Combine(::testing::Values(Choices(false, false),
                                         Choices(true, false),
                                         Choices(true, true)),
                       ::testing::Values(0, 1, 2)));

// A frame of a sequence that may have fields is twice as high as one of them.
TEST(H264SliceTest, WalksAFrameOfTwoFields) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.sequence.width = kWidth;
  slice.sequence.height = 5;
  slice.sequence.has_fields = true;
  slice.parameters.has_cabac = true;
  std::vector<uint8_t> payload = SliceHeader(slice, {}).Aligned();
  slice.header.data_bit = payload.size() * 8;
  H264RandomElements in(slice, size_t{kWidth} * 10, /*are_wild=*/false, random);
  H264BitsOut bits(payload);
  H264Syntax out(bits, slice.header);
  ASSERT_TRUE(H264Walk(slice, in, out).Run());
  EXPECT_THAT(CheckH264Slice(slice, payload), Optional(Eq(payload.size())));
}

}  // namespace
}  // namespace refold
