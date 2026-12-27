// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decoder makes the same pictures as x264, sample by sample. x264 makes
// them by its own code, to predict from them. And of streams that no encoder
// makes, for what x264 does not use, it makes the same as FFmpeg. A mistake in
// one picture goes on into those that are predicted from it, so that little
// stays unseen.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_decoder.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/testonly/h264_random_elements.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using Frames = std::vector<std::shared_ptr<const H264Frame>>;

// In the order of the stream.
template <class Decoder>
Frames Decode(std::span<const uint8_t> stream, Decoder &decoder) {
  H264ParameterSets sets;
  Frames frames;
  auto end = [&] {
    decoder.End();
    if (decoder.frame() != nullptr) frames.push_back(decoder.frame());
  };
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    uint32_t type = unit[0] & 31;
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
    sets.Read(type, payload);
    if (type != 1 && type != 5) continue;
    std::optional<H264ParameterSets::Slice> slice =
        sets.ReadSlice(type, unit[0] >> 5 & 3, payload);
    if (!slice.has_value() || !H264Decoder::Knows(*slice)) {
      ADD_FAILURE() << "a slice is not known";
      return {};
    }
    if (decoder.BeginsPicture(*slice)) end();
    decoder.Begin(*slice);
    H264BitsIn bits(std::span<const uint8_t>(payload).subspan(
        (slice->header.data_bit + 7) / 8));
    H264Syntax in(bits, slice->header);
    EXPECT_TRUE(H264Walk(*slice, in, decoder).Run());
  }
  end();
  return frames;
}

// Asks for what each block is predicted as, and checks at the end of the
// macroblock what it was told: the blocks before were finished, and one without
// coefficients stays as it was predicted, until the deblocking.
class Foreseeing : public H264Decoder {
 public:
  void Begin(const H264ParameterSets::Slice &slice) {
    // The slice before may have ended within a macroblock.
    Forget();
    chroma_blocks_ = slice.sequence.chroma * 4;
    H264Decoder::Begin(slice);
  }
  bool Coefficients(const H264Place &place, H264Block kind, uint32_t near,
                    uint32_t rows, std::span<const int32_t> values) {
    Foresee(place, kind);
    asked_.push_back({.kind = kind,
                      .block = place.block,
                      .samples = SamplesOf(place.macroblock)});
    if (std::ranges::any_of(values, [](int32_t value) { return value != 0; })) {
      Fill(place, kind);
    }
    return H264Decoder::Coefficients(place, kind, near, rows, values);
  }
  bool EndOfSlice(const H264Place &place, bool value) {
    H264Decoder::EndOfSlice(place, value);
    Blocks end = SamplesOf(place.macroblock);
    for (const Asked &asked : asked_) Check(place, asked, end);
    Forget();
    return value;
  }

  // How many blocks with coefficients were asked for, of luma and of chroma,
  // and how many of them were other samples in the end.
  std::array<size_t, 2> full() const { return full_; }
  std::array<size_t, 2> changed() const { return changed_; }

 private:
  // The samples of each 4x4 block in the order of coding: 16 of luma, and those
  // of each chroma plane.
  using Blocks = std::vector<std::vector<uint16_t>>;
  struct Asked {
    H264Block kind = H264Block::kLumaDc;
    uint32_t block = 0;
    Blocks samples;
  };

  void Forget() {
    asked_.clear();
    is_full_.fill(false);
  }

  // The blocks that these coefficients are for.
  void Fill(const H264Place &place, H264Block kind) {
    size_t chroma =
        place.plane == 0 ? 0 : 16 + size_t{place.plane - 1} * chroma_blocks_;
    switch (kind) {
      case H264Block::kLumaDc:
        std::fill_n(is_full_.begin(), 16, true);
        break;
      case H264Block::kLumaAc:
      case H264Block::kLuma4x4:
        is_full_[place.block] = true;
        break;
      case H264Block::kLuma8x8:
        std::ranges::fill(std::span(is_full_).subspan(place.block, 4), true);
        break;
      case H264Block::kChromaDc:
        std::ranges::fill(std::span(is_full_).subspan(chroma, chroma_blocks_),
                          true);
        break;
      case H264Block::kChromaAc:
        is_full_[chroma + place.block] = true;
        break;
    }
  }

  void Check(const H264Place &place, const Asked &asked, const Blocks &end) {
    bool is_chroma = asked.kind == H264Block::kChromaDc ||
                     asked.kind == H264Block::kChromaAc;
    bool is_dc = asked.kind == H264Block::kLumaDc;
    uint32_t size = asked.kind == H264Block::kLuma8x8 ? 4 : 1;
    // Its luma is predicted as a whole.
    bool is_whole = !place.now->is_intra() || place.now->is_whole_intra();
    for (size_t i = 0; i < end.size(); ++i) {
      bool is_same = asked.samples[i] == end[i];
      bool is_luma = i < 16;
      if (is_luma && (is_chroma || (!is_dc && i < asked.block))) {
        EXPECT_TRUE(is_same) << "a block before is not finished: " << i;
        continue;
      }
      bool is_asked = is_luma ? is_dc || i - asked.block < size : is_chroma;
      bool is_predicted =
          is_asked || (is_luma ? is_whole : !place.now->is_intra());
      if (!is_predicted) continue;
      if (!is_full_[i]) {
        EXPECT_TRUE(is_same) << "not as it is predicted: " << i;
      } else if (is_asked) {
        size_t which = is_luma ? 0 : 1;
        ++full_[which];
        if (!is_same) ++changed_[which];
      }
    }
  }

  Blocks SamplesOf(size_t macroblock) const {
    Blocks blocks;
    size_t in_row = frame()->planes[0].width / 16;
    for (size_t plane = 0; plane < 3; ++plane) {
      size_t count = plane == 0 ? 16 : chroma_blocks_;
      const H264Plane &from = frame()->planes[plane];
      size_t width = plane == 0 ? 16 : 8;
      size_t height = plane == 0 ? 16 : count * 2;
      for (size_t i = 0; i < count; ++i) {
        size_t x = i % 2 * 4 + (plane == 0 ? i / 4 % 2 * 8 : 0);
        size_t y = plane == 0 ? i / 2 % 2 * 4 + i / 8 * 8 : i / 2 * 4;
        x += macroblock % in_row * width;
        y += macroblock / in_row * height;
        std::vector<uint16_t> &samples = blocks.emplace_back();
        for (size_t row = 0; row < 4; ++row) {
          auto line =
              std::span(from.samples).subspan((y + row) * from.width + x, 4);
          samples.insert(samples.end(), line.begin(), line.end());
        }
      }
    }
    return blocks;
  }

  uint32_t chroma_blocks_ = 0;
  std::vector<Asked> asked_;
  std::array<bool, 32> is_full_ = {};
  std::array<size_t, 2> full_ = {};
  std::array<size_t, 2> changed_ = {};
};

class H264PicturesTest : public ::testing::TestWithParam<const char *> {};

TEST_P(H264PicturesTest, AreThoseThatAnotherProgramMade) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> expected,
                       ReadTestVideo(std::string(GetParam()) + ".yuv"));
  Foreseeing decoder;
  Frames frames = Decode(stream, decoder);
  ASSERT_FALSE(frames.empty());
  std::ranges::stable_sort(frames, {}, [](const auto &frame) {
    return std::pair(frame->period, frame->order);
  });
  // Samples of more than 8 bits take two bytes, the lower one first.
  std::string name = GetParam();
  size_t bytes = name == "ten_bits" || name == "random_deep" ? 2 : 1;
  size_t at = 0;
  for (size_t i = 0; i < frames.size(); ++i) {
    for (size_t plane = 0; plane < 3; ++plane) {
      const H264Plane &made = frames[i]->planes[plane];
      size_t wrong = 0;
      size_t first = 0;
      ASSERT_LE(at + made.samples.size() * bytes, expected.size());
      for (size_t j = 0; j < made.samples.size(); ++j) {
        uint32_t sample = expected[at];
        if (bytes == 2) sample |= uint32_t{expected[at + 1]} << 8;
        at += bytes;
        if (sample == made.samples[j]) continue;
        if (wrong++ == 0) first = j;
      }
      ASSERT_EQ(wrong, 0U) << "picture " << i << ", plane " << plane << ", at "
                           << first % made.width << ", " << first / made.width;
    }
  }
  EXPECT_EQ(at, expected.size());

  // Nearly all coefficients change something.
  EXPECT_GT(decoder.full()[0], 0U);
  for (size_t i = 0; i < 2; ++i) {
    EXPECT_GE(decoder.changed()[i], decoder.full()[i] * 8 / 10);
  }
  // To be asked changes nothing.
  H264Decoder plain;
  Frames again = Decode(stream, plain);
  std::ranges::stable_sort(again, {}, [](const auto &frame) {
    return std::pair(frame->period, frame->order);
  });
  ASSERT_EQ(again.size(), frames.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    for (size_t plane = 0; plane < 3; ++plane) {
      ASSERT_TRUE(again[i]->planes[plane].samples ==
                  frames[i]->planes[plane].samples)
          << "picture " << i << ", plane " << plane;
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    Streams, H264PicturesTest,
    ::testing::Values("cautious", "chroma_422", "fine", "high", "intra", "main",
                      "mono", "open", "random", "random_corners", "random_deep",
                      "random_forward", "random_gaps", "random_steps", "scaled",
                      "slices", "temporal", "ten_bits"));

// Numbers that no stream should have, for all that the pictures depend on, and
// the largest elements. References and the pictures before may be missing.
class Wild {
 public:
  // Some slices stop within a macroblock if `may_stop`.
  explicit Wild(uint32_t seed, bool may_stop = true)
      : random_(seed), may_stop_(may_stop) {}

  template <class Decoder>
  Frames Pictures() {
    Decoder decoder;
    H264ParameterSets::Slice slice;
    slice.parameters.has_cabac = true;
    Frames frames;
    for (int i = 0; i < 40; ++i) {
      if (Below(4) == 0) ChooseSequence(slice.sequence);
      ChooseParameters(slice.parameters);
      ChooseHeader(slice);
      EXPECT_TRUE(H264Decoder::Knows(slice));
      decoder.Begin(slice);
      uint32_t size = slice.sequence.width * slice.sequence.height;
      if (may_stop_ && Below(3) == 0) {
        // Any bytes, which end or make no sense somewhere within a macroblock.
        std::vector<uint8_t> bytes(Below(400));
        for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random_());
        H264BitsIn bits(bytes);
        H264Syntax in(bits, slice.header);
        H264Walk(slice, in, decoder).Run();
      } else {
        size_t left = 1 + Below(size - slice.header.first_macroblock);
        H264RandomElements in(slice, left, /*are_wild=*/true, random_);
        EXPECT_TRUE(H264Walk(slice, in, decoder).Run());
      }
      if (Below(2) == 0) decoder.End();
      frames.push_back(decoder.frame());
    }
    decoder.End();
    return frames;
  }

 private:
  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  int32_t UpTo(int32_t most) {
    return static_cast<int32_t>(Below(static_cast<uint32_t>(2 * most + 1))) -
           most;
  }
  // Any number, or a small one.
  int32_t Any() {
    return Below(2) == 0 ? UpTo(3) : static_cast<int32_t>(random_());
  }

  void ChooseSequence(H264Sequence &sequence) {
    sequence.width = 1 + Below(4);
    sequence.height = 1 + Below(4);
    sequence.chroma = Below(3);
    sequence.luma_bits = 8 + Below(7);
    sequence.chroma_bits = 8 + Below(7);
    sequence.direct_8x8 = Below(2) == 0;
    sequence.most_references = Below(17);
    sequence.frame_number_bits = 4 + Below(13);
    sequence.order_type = Below(3);
    sequence.order_bits = 4 + Below(13);
    sequence.order_offset = Any();
    sequence.bottom_offset = Any();
    sequence.order_offsets.clear();
    for (uint32_t count = Below(4); count > 0; --count) {
      sequence.order_offsets.push_back(Any());
    }
  }

  void ChooseParameters(H264Parameters &parameters) {
    parameters.has_8x8 = Below(2) == 0;
    parameters.has_constrained_intra = Below(2) == 0;
    parameters.weighs_p = Below(2) == 0;
    parameters.weighs_b = Below(3);
    parameters.chroma_quantizers = {UpTo(12), UpTo(12)};
    parameters.scaling.reset();
    if (Below(2) == 0) return;
    parameters.scaling.emplace().small[Below(6)].emplace().fill(255);
    parameters.scaling->large[Below(2)].emplace().fill(255);
  }

  std::vector<H264Step> Steps(uint32_t operations) {
    std::vector<H264Step> steps(Below(4));
    for (H264Step &step : steps) {
      step = {
          .operation = Below(operations),
          .number = Below(4) == 0 ? static_cast<uint32_t>(random_()) : Below(4),
          .second = Below(3)};
    }
    return steps;
  }

  void ChooseHeader(H264ParameterSets::Slice &slice) {
    H264SliceHeader &header = slice.header;
    const H264Sequence &sequence = slice.sequence;
    header.type = std::array{H264SliceType::kI, H264SliceType::kP,
                             H264SliceType::kB}[Below(3)];
    header.context_table = header.type == H264SliceType::kI ? 0 : 1 + Below(3);
    header.first_macroblock = Below(sequence.width * sequence.height);
    header.quantizer =
        static_cast<int32_t>(Below(52 + 6 * (sequence.luma_bits - 8))) -
        6 * static_cast<int32_t>(sequence.luma_bits - 8);
    header.is_reference = Below(3) != 0;
    header.idr.reset();
    if (Below(8) == 0) header.idr = Below(2);
    header.is_long_term = Below(2) == 0;
    header.frame_number = Below(1U << sequence.frame_number_bits);
    header.order = Below(1U << sequence.order_bits);
    header.order_deltas = {Any(), Any()};
    header.is_direct_spatial = Below(2) == 0;
    header.markings.reset();
    if (Below(2) == 0) header.markings = Steps(7);
    header.deblocking = Below(3);
    header.deblocking_offsets = {UpTo(6), UpTo(6)};
    header.weight_bits = {Below(8), Below(8)};
    for (size_t list = 0; list < 2; ++list) {
      header.references[list] = 1 + Below(32);
      header.reorderings[list] = Steps(3);
      header.weights[list].assign(header.references[list], {});
      for (H264Weight &weight : header.weights[list]) {
        for (size_t plane = 0; plane < 3; ++plane) {
          weight.weights[plane] = static_cast<int32_t>(Below(257)) - 128;
          weight.offsets[plane] = static_cast<int32_t>(Below(256)) - 128;
        }
      }
    }
  }

  std::mt19937 random_;
  bool may_stop_;
};

void ExpectSame(const Frames &frames, const Frames &others, uint32_t seed) {
  ASSERT_EQ(frames.size(), others.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    EXPECT_EQ(frames[i]->order, others[i]->order);
    for (size_t plane = 0; plane < 3; ++plane) {
      EXPECT_TRUE(frames[i]->planes[plane].samples ==
                  others[i]->planes[plane].samples)
          << "seed " << seed << ", slice " << i << ", plane " << plane;
    }
  }
}

TEST(H264DecoderTest, MakesTheSamePicturesOfAnything) {
  for (uint32_t seed = 0; seed < 50; ++seed) {
    ExpectSame(Wild(seed).Pictures<Foreseeing>(),
               Wild(seed).Pictures<Foreseeing>(), seed);
    ExpectSame(Wild(seed).Pictures<H264Decoder>(),
               Wild(seed).Pictures<H264Decoder>(), seed);
  }
}

TEST(H264DecoderTest, ToBeAskedChangesNoWholeSlice) {
  for (uint32_t seed = 0; seed < 50; ++seed) {
    ExpectSame(Wild(seed, /*may_stop=*/false).Pictures<Foreseeing>(),
               Wild(seed, /*may_stop=*/false).Pictures<H264Decoder>(), seed);
  }
}

// What it does not know, or could not hold the numbers of.
TEST(H264DecoderTest, KnowsWhatItCanMake) {
  H264ParameterSets::Slice good;
  good.parameters.has_cabac = true;
  good.sequence.width = 120;
  good.sequence.height = 68;
  good.sequence.most_references = 16;
  EXPECT_TRUE(H264Decoder::Knows(good));
  auto knows = [&](auto change) {
    H264ParameterSets::Slice slice = good;
    change(slice);
    return H264Decoder::Knows(slice);
  };
  using Slice = H264ParameterSets::Slice;
  EXPECT_FALSE(knows([](Slice &slice) { slice.parameters.has_cabac = false; }));
  EXPECT_FALSE(knows([](Slice &slice) { slice.sequence.has_fields = true; }));
  EXPECT_FALSE(knows([](Slice &slice) { slice.sequence.chroma = 3; }));
  EXPECT_FALSE(
      knows([](Slice &slice) { slice.sequence.may_skip_transform = true; }));
  EXPECT_FALSE(
      knows([](Slice &slice) { slice.sequence.most_references = 17; }));
  EXPECT_FALSE(knows([](Slice &slice) { slice.sequence.width = 400; }));
  EXPECT_FALSE(
      knows([](Slice &slice) { slice.parameters.chroma_quantizers[1] = 13; }));
  EXPECT_FALSE(
      knows([](Slice &slice) { slice.parameters.chroma_quantizers[0] = -13; }));
  EXPECT_FALSE(knows([](Slice &slice) { slice.header.weight_bits[1] = 8; }));
  EXPECT_FALSE(knows([](Slice &slice) {
    slice.header.weights[0].push_back({.weights = {0, 129, 0}, .offsets = {}});
  }));
  EXPECT_FALSE(knows([](Slice &slice) {
    slice.header.weights[1].push_back({.weights = {}, .offsets = {0, 0, 128}});
  }));
  EXPECT_FALSE(knows([](Slice &slice) { slice.header.deblocking = 3; }));
  EXPECT_FALSE(
      knows([](Slice &slice) { slice.header.deblocking_offsets[0] = 7; }));
}

}  // namespace
}  // namespace refold
