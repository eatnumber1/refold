// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/h264_fast_model.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/hash.h"
#include "refold/mixing_coder.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/h264_test_slices.h"
#include "refold/testonly/test_videos.h"

// The models of H.264 for the normal archive. These are tests, as no proof
// could be made of the whole: what a slice gives back depends on some 70,000
// cells or more and on loops over all of its elements, more than the solver
// takes (DESIGN.md 7.1). What they are made of is proven: the steps of the
// coders, the plain bits, and how a size is written (level_size_proof.cc). One
// class with the same calls foresees both ways, so what is left to go wrong is
// a value that is read before it is known, and that shows in these.
namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::SizeIs;

// H264Model, and what the test expects of it.
struct SmallModel {
  // Of what a stream is left with, in percent.
  static constexpr size_t kMostLeft = 90;
  // Of what is packed in WritesTheSameBytesForGood.
  static constexpr size_t kSize = 105'576;
  static constexpr std::string_view kHash =
      "0b4590c5c051c5bbfc876809f7e933b3a39c30a891cc5a3561157eabd0e05fad";

  static bool Knows(const H264Sequence &sequence) {
    return H264Model::Knows(sequence);
  }

  // Packs, or unpacks what it is given.
  template <bool kReads>
  class Both {
   public:
    template <class... Record>
    explicit Both(const Record &...record) : coder_(record...) {}
    H264Model &model() { return model_; }
    std::vector<uint8_t> Finish() { return coder_.Finish(); }

   private:
    MixingCoder coder_;
    H264Model model_{coder_};
  };
};

// The same of H264FastModel.
struct FastModel {
  static constexpr size_t kMostLeft = 92;
  static constexpr size_t kSize = 108'060;
  static constexpr std::string_view kHash =
      "cc602eb51fc391edfd7d3bb1215c865560c5d793d23a2d2d44a5dd3f4fc3e5d7";

  static bool Knows(const H264Sequence &sequence) {
    return H264FastModel<FastReader>::Knows(sequence);
  }

  template <bool kReads>
  class Both {
   public:
    template <class... Record>
    explicit Both(const Record &...record) : coder_(record...) {}
    H264FastModel<FastCoder<kReads>> &model() { return model_; }
    std::vector<uint8_t> Finish() { return coder_.Finish(); }

   private:
    FastCoder<kReads> coder_;
    FastContexts<FastCoder<kReads>> rare_{
        coder_, H264FastModel<FastCoder<kReads>>::kKinds};
    H264FastModel<FastCoder<kReads>> model_{coder_, rare_};
  };
};

template <class Model>
std::vector<uint8_t> Pack(const std::vector<H264TestSlice> &slices) {
  typename Model::template Both<false> packer;
  for (const H264TestSlice &test : slices) {
    H264BitsIn bits(test.data);
    H264Syntax in(bits, test.slice.header);
    packer.model().Begin(test.slice);
    EXPECT_TRUE(H264Walk(test.slice, in, packer.model()).Run());
  }
  return packer.Finish();
}

// Whether they come out of `packed`, with nothing but their headers.
template <class Model>
bool Unpacks(std::span<const uint8_t> packed,
             const std::vector<H264TestSlice> &slices) {
  typename Model::template Both<true> unpacker(packed);
  bool is_same = true;
  for (const H264TestSlice &test : slices) {
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H264Syntax out(bits, test.slice.header);
    unpacker.model().Begin(test.slice);
    is_same &= H264Walk(test.slice, unpacker.model(), out).Run() &&
               written == test.data;
  }
  return is_same;
}

template <class Model>
class H264ModelTest : public ::testing::Test {};

using Models = ::testing::Types<SmallModel, FastModel>;
TYPED_TEST_SUITE(H264ModelTest, Models);

TYPED_TEST(H264ModelTest, GivesEachSliceBackInLess) {
  for (std::string_view name : {"high", "intra", "main", "fine", "slices",
                                "temporal", "ten_bits", "chroma_422", "mono"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    std::vector<H264TestSlice> slices = H264TestSlicesOf(stream);
    ASSERT_THAT(slices, SizeIs(Gt(29U)));
    std::vector<uint8_t> packed = Pack<TypeParam>(slices);
    size_t size = 0;
    for (const H264TestSlice &test : slices) size += test.data.size();
    EXPECT_THAT(packed.size(), Lt(size * TypeParam::kMostLeft / 100));
    EXPECT_TRUE(Unpacks<TypeParam>(packed, slices));
  }
}

// Without them these took 178,887, 18,965, 22,003 and 16,017 bytes.
TEST(H264SmallModelTest, ForeseesSignsFromThePictures) {
  auto size_of = [](std::string_view name) {
    absl::StatusOr<std::vector<uint8_t>> stream = ReadTestVideo(name);
    EXPECT_THAT(stream, IsOk());
    return stream.ok() ? Pack<SmallModel>(H264TestSlicesOf(*stream)).size() : 0;
  };
  EXPECT_THAT(size_of("fine"), Lt(176000U));
  EXPECT_THAT(size_of("intra"), Lt(18'300U));
  EXPECT_THAT(size_of("high"), Lt(21'900U));
  EXPECT_THAT(size_of("main"), Lt(15'900U));
}

// Pictures of random elements, some of them the largest that there are, in one
// or two slices each. Some pictures are of another size or kind than the last.
std::vector<H264TestSlice> WildSlices(std::mt19937 &random, size_t pictures) {
  std::vector<H264TestSlice> slices;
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
      H264TestSlice test = {.slice = slice, .data = {}};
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

TYPED_TEST(H264ModelTest, GivesBackWhatNoEncoderWouldMake) {
  std::mt19937 random(1);
  for (int round = 0; round < 10; ++round) {
    std::vector<H264TestSlice> slices = WildSlices(random, 40);
    EXPECT_TRUE(Unpacks<TypeParam>(Pack<TypeParam>(slices), slices));
  }
}

// H264PackWriter only reads a slice, and takes it if is_exact() says so;
// CheckH264Slice writes it too, and compares. Each finds the same to be slices.
// That CABAC comes back is proven (core/proof/cabac_step_proof.cc). That each
// element is read in only one way is not: the walk has loops over all elements,
// and the solver takes no more than some steps of it.
TEST(H264FastModelTest, ToReadASliceTellsAsMuchAsToWriteItToo) {
  std::mt19937 random(3);
  size_t taken = 0;
  size_t inexact = 0;
  size_t refused = 0;
  for (const H264TestSlice &test : WildSlices(random, 150)) {
    for (int round = 0; round < 40; ++round) {
      std::vector<uint8_t> data = test.data;
      // The first bits, the last ones, any others, or none.
      size_t at = random() % data.size();
      if (round % 4 == 1) at = random() % std::min<size_t>(data.size(), 2);
      if (round % 4 == 2) at = data.size() - 1;
      if (round % 4 != 0) data[at] ^= static_cast<uint8_t>(1U << random() % 8);
      if (round % 8 == 1) data[0] = 0xFF;
      if (round % 8 == 3) data.resize(at);

      std::optional<size_t> end = CheckH264Slice(test.slice, data);

      FastModel::Both<false> packer;
      H264BitsIn bits(data);
      H264Syntax in(bits, test.slice.header);
      packer.model().Begin(test.slice);
      bool is_slice =
          H264Walk(test.slice, in, packer.model()).Run() && bits.ok();
      ASSERT_EQ(is_slice && bits.is_exact(), end.has_value())
          << "round " << round;
      if (!is_slice) ++refused;
      if (is_slice && !bits.is_exact()) ++inexact;
      if (!end.has_value()) continue;
      ++taken;
      EXPECT_EQ((bits.position() + 7) / 8, *end);
    }
  }
  EXPECT_THAT(taken, Gt(1000U));
  EXPECT_THAT(inexact, Gt(100U));
  EXPECT_THAT(refused, Gt(1000U));
}

// Those that the decoder does not know have no signs that are foreseen.
TEST(H264SmallModelTest, GivesBackSlicesThatTheDecoderDoesNotKnow) {
  std::mt19937 random(2);
  std::vector<H264TestSlice> slices = WildSlices(random, 60);
  for (size_t i = 0; i < slices.size(); ++i) {
    slices[i].slice.sequence.may_skip_transform = i / 3 % 2 == 0;
  }
  EXPECT_TRUE(Unpacks<SmallModel>(Pack<SmallModel>(slices), slices));
}

// What a reader does for some slices has a limit by this number.
TEST(H264SmallModelTest, CountsEachMacroblockThatTakesTime) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("intra"));
  H264TestSlice test = H264TestSlicesOf(stream)[0];
  uint64_t size =
      uint64_t{test.slice.sequence.width} * test.slice.sequence.frame_height();
  for (bool is_known : {true, false}) {
    test.slice.sequence.may_skip_transform = !is_known;
    MixingCoder coder;
    H264Model model(coder);
    // The same picture, again and again.
    for (uint64_t i = 1; i <= 3; ++i) {
      H264BitsIn bits(test.data);
      H264Syntax in(bits, test.slice.header);
      model.Begin(test.slice);
      ASSERT_TRUE(H264Walk(test.slice, in, model).Run());
      EXPECT_THAT(model.macroblocks(), Eq(size * (is_known ? i + 1 : i)));
    }
  }
}

// A slice may be lost, or stand elsewhere than it should.
TYPED_TEST(H264ModelTest, GivesBackSlicesInAnyOrder) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("slices"));
  std::vector<H264TestSlice> slices = H264TestSlicesOf(stream);
  std::ranges::shuffle(slices, std::mt19937(1));
  EXPECT_TRUE(Unpacks<TypeParam>(Pack<TypeParam>(slices), slices));
}

// Of a damaged record the walk may take what is still a slice, but nothing may
// be read or written where it should not be.
TYPED_TEST(H264ModelTest, SurvivesDamage) {
  std::mt19937 random(1);
  std::vector<H264TestSlice> slices = WildSlices(random, 8);
  const std::vector<uint8_t> packed = Pack<TypeParam>(slices);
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
    if (!Unpacks<TypeParam>(damaged, slices)) ++differ;
  }
  EXPECT_THAT(differ, Gt(290U));
}

TYPED_TEST(H264ModelTest, KnowsPicturesUpToTheLargestOfLevel52) {
  H264Sequence sequence;
  sequence.width = 256;
  sequence.height = 144;
  EXPECT_TRUE(TypeParam::Knows(sequence));
  sequence.height = 145;
  EXPECT_FALSE(TypeParam::Knows(sequence));
  sequence.height = 72;
  sequence.has_fields = true;
  EXPECT_TRUE(TypeParam::Knows(sequence));
  sequence.height = 73;
  EXPECT_FALSE(TypeParam::Knows(sequence));
}

// Stored data depends on these. If they differ, the format needs a new version,
// and the old model stays.
TYPED_TEST(H264ModelTest, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  std::vector<uint8_t> packed = Pack<TypeParam>(WildSlices(random, 60));
  EXPECT_THAT(packed, SizeIs(TypeParam::kSize));
  Blake3 hash;
  hash.Update(packed);
  EXPECT_THAT(hash.Hex(), Eq(TypeParam::kHash));
}

}  // namespace
}  // namespace refold
