// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_slice.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/answers.h"
#include "refold/h264_nal.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_syntax.h"
#include "refold/testonly/h265_random_elements.h"
#include "refold/testonly/h265_random_slices.h"
#include "refold/testonly/h265_test_slices.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Le;
using ::testing::Lt;
using ::testing::SizeIs;

// All elements of a slice as a list of numbers: one side of a walk writes it,
// and another reads it.
class ElementsOut {
 public:
  // The samples of a block that says them.
  struct Samples {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t size = 0;
    std::vector<uint8_t> bytes;
  };

  bool ok() const { return true; }
  void Start(H265Start start) { starts_.insert(start); }
  void KeepForBelow() {}
  void KeepForNext() {}
  void EndOfPart() {}
  void Restart() {}
  bool EndOfSlice(const H265Place &, bool value) { return Put(value); }
  uint8_t Padding(uint8_t value) { return Put(value); }

  bool MergesOffsets(const H265Place &, bool, bool value) { return Put(value); }
  uint32_t OffsetType(const H265Place &, uint32_t, uint32_t value) {
    return Put(value);
  }
  uint32_t Offset(const H265Place &, uint32_t, uint32_t, uint32_t, uint32_t,
                  uint32_t, uint32_t value) {
    return Put(value);
  }
  bool OffsetSign(const H265Place &, bool value) { return Put(value); }
  uint32_t OffsetBand(const H265Place &, uint32_t, uint32_t value) {
    return Put(value);
  }
  uint32_t OffsetEdge(const H265Place &, uint32_t, uint32_t value) {
    return Put(value);
  }

  bool Split(const H265Place &, uint32_t, bool value) { return Put(value); }
  bool Lossless(const H265Place &, bool value) {
    if (value) ++lossless_;
    return Put(value);
  }
  bool Skipped(const H265Place &, uint32_t, bool value) { return Put(value); }
  bool Intra(const H265Place &, bool value) { return Put(value); }
  H265Shape Shape(const H265Place &, bool, bool, H265Shape value) {
    shapes_.insert(value);
    return Put(value);
  }
  bool HasSamples(const H265Place &place, bool value) {
    if (value)
      samples_.push_back(
          {.x = place.x, .y = place.y, .size = place.size, .bytes = {}});
    return Put(value);
  }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t sample : samples) Put(sample);
    samples_.back().bytes.assign(samples.begin(), samples.end());
  }

  using Modes = std::array<uint32_t, 3>;
  bool IsForeseen(const H265Place &, uint32_t, bool value) {
    return Put(value);
  }
  uint32_t ForeseenMode(const H265Place &, const Modes &, uint32_t value) {
    return Put(value);
  }
  uint32_t OtherMode(const H265Place &, uint32_t, const Modes &,
                     uint32_t value) {
    return Put(value);
  }
  uint32_t ChromaMode(const H265Place &, uint32_t, uint32_t value) {
    return Put(value);
  }

  bool Merges(const H265Place &, const H265Part &, bool value) {
    return Put(value);
  }
  uint32_t Candidate(const H265Place &, const H265Part &, uint32_t,
                     uint32_t value) {
    return Put(value);
  }
  uint32_t Lists(const H265Place &, const H265Part &, bool, uint32_t value) {
    return Put(value);
  }
  uint32_t Reference(const H265Place &, const H265Part &, uint32_t,
                     uint32_t value) {
    return Put(value);
  }
  std::array<int32_t, 2> Motion(const H265Place &, const H265Part &,
                                std::array<int32_t, 2> value) {
    for (int32_t one : value) Put(one);
    return value;
  }
  bool Predictor(const H265Place &, const H265Part &, bool value) {
    return Put(value);
  }

  bool HasResidual(const H265Place &, bool value) { return Put(value); }
  bool SplitTransform(const H265Place &, const H265Transform &, bool value) {
    return Put(value);
  }
  bool HasChroma(const H265Place &, const H265Transform &, uint32_t, uint32_t,
                 std::array<uint32_t, 2>, bool value) {
    return Put(value);
  }
  bool HasLuma(const H265Place &, const H265Transform &, uint32_t, bool value) {
    return Put(value);
  }
  int32_t QuantizerChange(const H265Place &, int32_t value) {
    if (value != 0) ++quantizers_;
    return Put(value);
  }
  bool ChangesChromaQuantizer(const H265Place &, bool value) {
    return Put(value);
  }
  uint32_t ChromaQuantizer(const H265Place &, uint32_t, uint32_t value) {
    return Put(value);
  }
  void Block(const H265Place &, H265Block &block, std::span<int32_t> values) {
    Put(block.skips_transform);
    if (block.skips_transform) ++skipped_transforms_;
    scans_.insert(block.scan);
    for (int32_t value : values) {
      Put(value);
      largest_ = std::max(largest_, std::abs(value));
    }
  }

  const std::vector<int32_t> &elements() const { return elements_; }
  const std::vector<struct Samples> &samples() const { return samples_; }
  const std::set<H265Start> &starts() const { return starts_; }
  const std::set<H265Shape> &shapes() const { return shapes_; }
  const std::set<uint32_t> &scans() const { return scans_; }
  size_t lossless() const { return lossless_; }
  size_t quantizers() const { return quantizers_; }
  size_t skipped_transforms() const { return skipped_transforms_; }
  int32_t largest() const { return largest_; }

 private:
  template <class Value>
  Value Put(Value value) {
    elements_.push_back(static_cast<int32_t>(value));
    return value;
  }

  std::vector<int32_t> elements_;
  std::vector<struct Samples> samples_;
  std::set<H265Start> starts_;
  std::set<H265Shape> shapes_;
  std::set<uint32_t> scans_;
  size_t lossless_ = 0;
  size_t quantizers_ = 0;
  size_t skipped_transforms_ = 0;
  int32_t largest_ = 0;
};

// The way back: all but the list itself follows from the walk.
class ElementsIn {
 public:
  explicit ElementsIn(std::span<const int32_t> elements)
      : elements_(elements) {}
  bool ok() const { return true; }
  bool at_end() const { return elements_.empty(); }

  void Start(H265Start) {}
  void KeepForBelow() {}
  void KeepForNext() {}
  void EndOfPart() {}
  void Restart() {}
  bool EndOfSlice(const H265Place &, bool) { return Take() != 0; }
  uint8_t Padding(uint8_t) { return static_cast<uint8_t>(Take()); }

  bool MergesOffsets(const H265Place &, bool, bool) { return Take() != 0; }
  uint32_t OffsetType(const H265Place &, uint32_t, uint32_t) {
    return Number();
  }
  uint32_t Offset(const H265Place &, uint32_t, uint32_t, uint32_t, uint32_t,
                  uint32_t, uint32_t) {
    return Number();
  }
  bool OffsetSign(const H265Place &, bool) { return Take() != 0; }
  uint32_t OffsetBand(const H265Place &, uint32_t, uint32_t) {
    return Number();
  }
  uint32_t OffsetEdge(const H265Place &, uint32_t, uint32_t) {
    return Number();
  }

  bool Split(const H265Place &, uint32_t, bool) { return Take() != 0; }
  bool Lossless(const H265Place &, bool) { return Take() != 0; }
  bool Skipped(const H265Place &, uint32_t, bool) { return Take() != 0; }
  bool Intra(const H265Place &, bool) { return Take() != 0; }
  H265Shape Shape(const H265Place &, bool, bool, H265Shape) {
    return static_cast<H265Shape>(Take());
  }
  bool HasSamples(const H265Place &, bool) { return Take() != 0; }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t &sample : samples) sample = static_cast<uint8_t>(Take());
  }

  using Modes = std::array<uint32_t, 3>;
  bool IsForeseen(const H265Place &, uint32_t, bool) { return Take() != 0; }
  uint32_t ForeseenMode(const H265Place &, const Modes &, uint32_t) {
    return Number();
  }
  uint32_t OtherMode(const H265Place &, uint32_t, const Modes &, uint32_t) {
    return Number();
  }
  uint32_t ChromaMode(const H265Place &, uint32_t, uint32_t) {
    return Number();
  }

  bool Merges(const H265Place &, const H265Part &, bool) { return Take() != 0; }
  uint32_t Candidate(const H265Place &, const H265Part &, uint32_t, uint32_t) {
    return Number();
  }
  uint32_t Lists(const H265Place &, const H265Part &, bool, uint32_t) {
    return Number();
  }
  uint32_t Reference(const H265Place &, const H265Part &, uint32_t, uint32_t) {
    return Number();
  }
  std::array<int32_t, 2> Motion(const H265Place &, const H265Part &,
                                std::array<int32_t, 2>) {
    int32_t x = Take();
    return {x, Take()};
  }
  bool Predictor(const H265Place &, const H265Part &, bool) {
    return Take() != 0;
  }

  bool HasResidual(const H265Place &, bool) { return Take() != 0; }
  bool SplitTransform(const H265Place &, const H265Transform &, bool) {
    return Take() != 0;
  }
  bool HasChroma(const H265Place &, const H265Transform &, uint32_t, uint32_t,
                 std::array<uint32_t, 2>, bool) {
    return Take() != 0;
  }
  bool HasLuma(const H265Place &, const H265Transform &, uint32_t, bool) {
    return Take() != 0;
  }
  int32_t QuantizerChange(const H265Place &, int32_t) { return Take(); }
  bool ChangesChromaQuantizer(const H265Place &, bool) { return Take() != 0; }
  uint32_t ChromaQuantizer(const H265Place &, uint32_t, uint32_t) {
    return Number();
  }
  void Block(const H265Place &, H265Block &block, std::span<int32_t> values) {
    block.skips_transform = Take() != 0;
    for (int32_t &value : values) value = Take();
  }

 private:
  int32_t Take() {
    if (elements_.empty()) return 0;
    int32_t element = elements_.front();
    elements_ = elements_.subspan(1);
    return element;
  }
  uint32_t Number() { return static_cast<uint32_t>(Take()); }

  std::span<const int32_t> elements_;
};

// What walks over the slices of a stream, one after another, keep.
struct State {
  H265Picture picture;
  H265KeptContexts kept;

  void Begin(const H265ParameterSets::Slice &slice) {
    if (!picture.GoesOnWith(slice)) EXPECT_TRUE(picture.Begin(slice));
  }
};

// What the walk finds in `test`.
ElementsOut Elements(const H265TestSlice &test, State &state) {
  H264BitsIn bits(test.data());
  H265Syntax in(bits, state.kept, test.slice.header);
  ElementsOut out;
  state.Begin(test.slice);
  EXPECT_TRUE(H265Walk(test.slice, state.picture, in, out).Run());
  return out;
}

TEST(H265SliceTest, TheStreamHasWhatWasWritten) {
  std::mt19937 random(1);
  for (int round = 0; round < 300; ++round) {
    H265ParameterSets::Slice slice = H265AnySlice(random);
    State state;
    state.Begin(slice);
    H265RandomElements elements(slice, state.picture.trees(), /*are_wild=*/true,
                                random);
    ElementsOut list;
    ASSERT_TRUE(H265Walk(slice, state.picture, elements, list).Run());
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H265Syntax out(bits, state.kept, slice.header);
    ElementsIn in(list.elements());
    state.picture.Begin(slice);
    ASSERT_TRUE(H265Walk(slice, state.picture, in, out).Run());
    EXPECT_TRUE(in.at_end());
    H265TestSlice test = {.slice = slice, .unit = {}, .payload = written};
    state.picture.Break();
    ElementsOut back = Elements(test, state);
    auto [one, other] = std::ranges::mismatch(back.elements(), list.elements());
    ASSERT_TRUE(one == back.elements().end() && other == list.elements().end())
        << "round " << round << ", element " << one - back.elements().begin()
        << " of " << list.elements().size();
  }
}

constexpr std::array<std::string_view, 5> kRandom = {
    "h265_plain", "h265_tiles", "h265_wavefronts", "h265_wide", "h265_full"};

class H265RandomStreamTest : public ::testing::TestWithParam<std::string_view> {
};

// One sample of a picture as FFmpeg writes it, in two bytes if it has more than
// eight bits.
uint32_t SampleAt(std::span<const uint8_t> picture, size_t at, uint32_t bits) {
  if (bits == 8) return picture[at];
  return picture[2 * at] | uint32_t{picture[2 * at + 1]} << 8;
}

// Another reader has to find the same in a stream: refold's own reader and
// writer may share a mistake. A block that says its samples shows it, as a
// decoder that took one element before for another finds others there.
TEST_P(H265RandomStreamTest, FFmpegFindsTheSameSamples) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       ReadTestVideo(absl::StrCat(GetParam(), ".265")));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> pictures,
                       ReadTestVideo(absl::StrCat(GetParam(), ".yuv")));
  std::vector<H265TestSlice> slices = H265TestSlicesOf(stream);
  const H265Sequence &sequence = slices.front().slice.sequence;
  uint32_t bits = sequence.luma_bits;
  size_t luma = size_t{sequence.width} * sequence.height;
  uint32_t across = sequence.chroma == 3 ? 1 : 2;
  uint32_t down = sequence.chroma == 1 ? 2 : 1;
  size_t chroma = luma / across / down;
  size_t size = (luma + 2 * chroma) * (bits > 8 ? 2 : 1);
  ASSERT_THAT(pictures, SizeIs(16 * size));
  State state;
  size_t blocks = 0;
  for (const H265TestSlice &test : slices) {
    std::span<const uint8_t> picture = std::span(pictures).subspan(
        static_cast<size_t>(test.slice.header.order) * size, size);
    ElementsOut out = Elements(test, state);
    // FFmpeg changes samples of smaller planes that it should not (its
    // restore_tqbypass_pixels takes their widths for those of the first plane).
    uint32_t planes =
        sequence.chroma == 3 || !test.slice.header.has_chroma_offsets ? 3 : 1;
    for (const auto &block : out.samples()) {
      ++blocks;
      size_t at = 0;
      auto next = [&](uint32_t count) {
        uint32_t value = 0;
        for (; count > 0; --count, ++at) {
          value = value << 1 | (block.bytes[at / 8] >> (7 - at % 8) & 1U);
        }
        return value;
      };
      for (uint32_t plane = 0; plane < planes; ++plane) {
        uint32_t x = plane == 0 ? block.x : block.x / across;
        uint32_t y = plane == 0 ? block.y : block.y / down;
        uint32_t columns = (1U << block.size) / (plane == 0 ? 1 : across);
        uint32_t rows = (1U << block.size) / (plane == 0 ? 1 : down);
        uint32_t stride = sequence.width / (plane == 0 ? 1 : across);
        size_t start = plane == 0 ? 0 : luma + (plane - 1) * chroma;
        uint32_t own = plane == 0 ? sequence.luma_sample_bits
                                  : sequence.chroma_sample_bits;
        for (uint32_t row = 0; row < rows; ++row) {
          for (uint32_t column = 0; column < columns; ++column) {
            uint32_t sample = next(own) << (bits - own);
            ASSERT_THAT(
                SampleAt(picture, start + size_t{y + row} * stride + x + column,
                         bits),
                Eq(sample))
                << "picture " << test.slice.header.order << " plane " << plane
                << " at " << x + column << " " << y + row;
          }
        }
      }
    }
  }
  EXPECT_THAT(blocks, Gt(25U));
}

INSTANTIATE_TEST_SUITE_P(Streams, H265RandomStreamTest,
                         ::testing::ValuesIn(kRandom), [](const auto &test) {
                           return std::string(test.param);
                         });

const std::vector<std::string> &X265Streams() {
  static const auto *const kStreams = new std::vector<std::string>(
      {"cautious", "chroma_422", "chroma_444", "fine", "lossless", "mono",
       "slices", "slow", "usual"});
  return *kStreams;
}

class H265StreamTest : public ::testing::TestWithParam<std::string> {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        stream_, ReadTestVideo(absl::StrCat("h265_", GetParam(), ".265")));
    slices_ = H265TestSlicesOf(stream_);
    ASSERT_THAT(slices_, SizeIs(Ge(kPictures)));
  }

  static constexpr size_t kPictures = 16;
  std::vector<uint8_t> stream_;
  std::vector<H265TestSlice> slices_;
};

TEST_P(H265StreamTest, EachSliceComesBack) {
  H265SliceChecker checker;
  for (const H265TestSlice &test : slices_) {
    ASSERT_OK_AND_ASSIGN(H265SliceChecker::Found found,
                         Present(checker.Check(test.slice, test.payload)));
    EXPECT_THAT(found.end, Eq(test.payload.size()));
    EXPECT_TRUE(found.has_right_sizes);
  }
}

// The way back begins with nothing but the headers and the list.
TEST_P(H265StreamTest, EachSliceComesBackFromAListOfItsElements) {
  State state;
  State back;
  for (const H265TestSlice &test : slices_) {
    ElementsOut list = Elements(test, state);
    std::vector<uint8_t> written;
    H264BitsOut bits(written);
    H265Syntax out(bits, back.kept, test.slice.header);
    ElementsIn in(list.elements());
    back.Begin(test.slice);
    ASSERT_TRUE(H265Walk(test.slice, back.picture, in, out).Run());
    EXPECT_TRUE(in.at_end());
    EXPECT_TRUE(std::ranges::equal(written, test.data()));
  }
}

INSTANTIATE_TEST_SUITE_P(X265, H265StreamTest,
                         ::testing::ValuesIn(X265Streams()),
                         [](const auto &test) { return test.param; });
// Those of make_h265 have segments that depend on others, and tiles.
INSTANTIATE_TEST_SUITE_P(Random, H265StreamTest,
                         ::testing::Values("full", "plain", "tiles",
                                           "wavefronts", "wide"),
                         [](const auto &test) { return test.param; });

// So that the tests above are of all that the walk knows.
TEST(H265SliceTest, TheStreamsHaveEachKindOfElement) {
  std::set<H265Start> starts;
  std::set<H265Shape> shapes;
  std::set<uint32_t> scans;
  size_t lossless = 0;
  size_t quantizers = 0;
  size_t skipped_transforms = 0;
  int32_t largest = 0;
  std::vector<std::string> names = X265Streams();
  names.emplace_back("tiles");
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                         ReadTestVideo(absl::StrCat("h265_", name, ".265")));
    State state;
    for (const H265TestSlice &test : H265TestSlicesOf(stream)) {
      ElementsOut list = Elements(test, state);
      starts.insert(list.starts().begin(), list.starts().end());
      if (name == "tiles") continue;
      shapes.insert(list.shapes().begin(), list.shapes().end());
      scans.insert(list.scans().begin(), list.scans().end());
      lossless += list.lossless();
      quantizers += list.quantizers();
      skipped_transforms += list.skipped_transforms();
      largest = std::max(largest, list.largest());
    }
  }
  EXPECT_THAT(starts, SizeIs(3));
  EXPECT_THAT(shapes, SizeIs(8));
  EXPECT_THAT(scans, SizeIs(3));
  EXPECT_THAT(lossless, Gt(100U));
  EXPECT_THAT(quantizers, Gt(100U));
  EXPECT_THAT(skipped_transforms, Gt(100U));
  EXPECT_THAT(largest, Gt(100));
}

absl::StatusOr<std::vector<H265TestSlice>> SlicesOf(std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream,
                   ReadTestVideo(absl::StrCat("h265_", name, ".265")));
  return H265TestSlicesOf(stream);
}

TEST(H265SliceTest, SaysWhetherTheSizesOfPartsAreRight) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("usual"));
  H265TestSlice &test = slices.front();
  const H265SliceHeader &header = test.slice.header;
  ASSERT_THAT(header.part_sizes, Gt(0U));
  // The last bit of the first size.
  size_t bit = header.part_sizes_at + header.part_size_bits - 1;
  test.payload[bit / 8] ^= static_cast<uint8_t>(0x80U >> bit % 8);
  H265SliceChecker checker;
  ASSERT_OK_AND_ASSIGN(H265SliceChecker::Found found,
                       Present(checker.Check(test.slice, test.payload)));
  EXPECT_THAT(found.end, Eq(test.payload.size()));
  EXPECT_FALSE(found.has_right_sizes);
}

// Sizes count the bytes that keep a start code from appearing, and take the
// bits that the header says.
TEST(H265SliceTest, WritesTheSizesOfParts) {
  H265SliceHeader header;
  header.part_sizes = 2;
  header.part_size_bits = 5;
  header.part_sizes_at = 3;
  header.data = 2;
  const std::vector<uint8_t> before = {0xFF, 0xFF, 7, 0, 0, 1, 8, 9, 10};
  const std::vector<size_t> parts = {7, 8};
  std::vector<uint8_t> payload = before;
  FillPartSizes(header, parts, payload);
  // 6 - 1 and 1 - 1: 111 00101 00000 111
  EXPECT_THAT(payload, ElementsAre(0xE5, 0x07, 7, 0, 0, 1, 8, 9, 10));
  payload = before;
  ClearPartSizes(header, payload);
  EXPECT_THAT(payload, ElementsAre(0xE0, 0x07, 7, 0, 0, 1, 8, 9, 10));
  // Sizes that do not fit, and another count of parts, change nothing.
  payload = before;
  FillPartSizes(header, std::span(parts).first(1), payload);
  EXPECT_THAT(payload, Eq(before));
  header.part_size_bits = 2;
  FillPartSizes(header, parts, payload);
  EXPECT_THAT(payload, Eq(before));
}

// A segment that depends on another says nothing without it.
TEST(H265SliceTest, DependsOnTheOneBefore) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("tiles"));
  size_t dependent = 0;
  for (size_t i = 0; i < slices.size(); ++i) {
    if (!slices[i].slice.header.is_dependent) continue;
    ++dependent;
    H265SliceChecker checker;
    EXPECT_FALSE(checker.Check(slices[i].slice, slices[i].payload).has_value());
    // Behind the slice that it goes on from, but not once that is forgotten.
    size_t first = i;
    while (slices[first].slice.header.is_dependent) --first;
    for (bool forgets : {false, true}) {
      for (size_t j = first; j < i; ++j) {
        ASSERT_TRUE(
            checker.Check(slices[j].slice, slices[j].payload).has_value());
      }
      if (forgets) checker.Forget();
      EXPECT_EQ(checker.Check(slices[i].slice, slices[i].payload).has_value(),
                !forgets);
    }
  }
  EXPECT_THAT(dependent, Gt(10U));
}

TEST(H265SliceTest, RefusesASliceThatIsCut) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("usual"));
  const H265TestSlice &test = slices.front();
  for (size_t size = 0; size < test.payload.size(); size += 7) {
    H265SliceChecker checker;
    EXPECT_FALSE(checker.Check(test.slice, std::span(test.payload).first(size))
                     .has_value());
  }
}

TEST(H265SliceTest, TheBeginningOfASliceMayGoOn) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("usual"));
  H265TestSlice &test = slices.front();
  H265Picture picture;
  size_t whole = test.payload.size();
  for (size_t size = 0; size < whole; size += 7) {
    H265SliceBeginning beginning = LookAtH265Slice(
        test.slice, std::span(test.payload).first(size), picture);
    EXPECT_TRUE(beginning.may_go_on);
    EXPECT_THAT(beginning.read, Le(size));
  }
  // It has ended, so only zeros may come.
  test.payload.resize(whole + 100);
  H265SliceBeginning beginning =
      LookAtH265Slice(test.slice, test.payload, picture);
  EXPECT_TRUE(beginning.may_go_on);
  EXPECT_THAT(beginning.read, Eq(whole));
  test.payload.back() = 1;
  beginning = LookAtH265Slice(test.slice, test.payload, picture);
  EXPECT_FALSE(beginning.may_go_on);
  EXPECT_THAT(beginning.read, Eq(whole));
  // Sets that do not fit together.
  test.slice.parameters.has_tiles = true;
  test.slice.parameters.tile_columns = 20;
  EXPECT_FALSE(LookAtH265Slice(test.slice, test.payload, picture).may_go_on);
  H265SliceChecker checker;
  EXPECT_FALSE(checker.Check(test.slice, test.payload).has_value());
}

// H265PackWriter only reads a slice, and takes it if is_exact() says so; the
// checker writes it too, and compares. Each finds the same to be slices. That
// CABAC comes back is proven (core/proof/cabac_step_proof.cc), but not yet that
// each element is read in only one way.
TEST(H265SliceTest, ToReadASliceTellsAsMuchAsToWriteItToo) {
  std::mt19937 random(1);
  size_t taken = 0;
  size_t inexact = 0;
  size_t refused = 0;
  for (int slices = 0; slices < 300; ++slices) {
    H265ParameterSets::Slice slice = H265AnySlice(random);
    State state;
    state.Begin(slice);
    H265RandomElements elements(slice, state.picture.trees(), /*are_wild=*/true,
                                random);
    std::vector<uint8_t> whole;
    H264BitsOut bits_out(whole);
    H265Syntax out(bits_out, state.kept, slice.header);
    ASSERT_TRUE(H265Walk(slice, state.picture, elements, out).Run());
    for (int round = 0; round < 40; ++round) {
      std::vector<uint8_t> payload = whole;
      // The first bits, the last ones, any others, those where a part begins or
      // ends, or none.
      size_t bit = random() % 8;
      size_t at = random() % payload.size();
      if (round % 5 == 1) at = random() % std::min<size_t>(payload.size(), 2);
      if (round % 5 == 2) at = payload.size() - 1;
      if (round % 5 == 3 && !out.parts().empty()) {
        at = out.parts()[random() % out.parts().size()] - random() % 2;
        at = std::min(at, payload.size() - 1);
      }
      if (round % 5 != 0) payload[at] ^= static_cast<uint8_t>(1U << bit);
      if (round % 10 == 1) payload[0] = 0xFF;
      if (round % 10 == 5) payload.resize(at);

      H265SliceChecker checker;
      std::optional<H265SliceChecker::Found> found =
          checker.Check(slice, payload);

      State other;
      other.Begin(slice);
      H264BitsIn bits_in(payload);
      H265Syntax in(bits_in, other.kept, slice.header);
      ElementsOut list;
      bool is_slice = H265Walk(slice, other.picture, in, list).Run();
      ASSERT_EQ(is_slice && bits_in.is_exact(), found.has_value())
          << "slice " << slices << ", round " << round;
      if (!is_slice) ++refused;
      if (is_slice && !bits_in.is_exact()) ++inexact;
      if (!found.has_value()) continue;
      ++taken;
      EXPECT_EQ((bits_in.position() + 7) / 8, found->end);
      EXPECT_EQ(other.picture.TakeWork(), found->work);
    }
  }
  EXPECT_THAT(taken, Gt(1000U));
  EXPECT_THAT(inexact, Gt(100U));
  EXPECT_THAT(refused, Gt(1000U));
}

TEST(H265SliceTest, OtherBytesAreFoundOutEarly) {
  ASSERT_OK_AND_ASSIGN(std::vector<H265TestSlice> slices, SlicesOf("usual"));
  H265TestSlice &test = slices.front();
  std::mt19937 random(1);
  size_t start = test.slice.header.data;
  test.payload.resize(1'000'000);
  H265Picture picture;
  for (int round = 0; round < 10; ++round) {
    for (uint8_t &byte : std::span(test.payload).subspan(start)) {
      byte = static_cast<uint8_t>(random());
    }
    H265SliceBeginning beginning =
        LookAtH265Slice(test.slice, test.payload, picture);
    EXPECT_FALSE(beginning.may_go_on);
    EXPECT_THAT(beginning.read, AllOf(Gt(start), Lt(200'000U)));
  }
}

// A damaged record could have a walk write much more than any slice has.
TEST(H265SliceTest, ASliceHasOnlySoManyBytes) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.sequence.width = 8192;
  slice.sequence.height = 4096;
  slice.sequence.luma_bits = 16;
  slice.sequence.chroma = 3;
  H265Picture picture;
  ASSERT_TRUE(picture.Begin(slice));
  H265RandomElements in(slice, picture.trees(), /*are_wild=*/true, random);
  std::vector<uint8_t> written;
  H264BitsOut bits(written);
  H265KeptContexts kept;
  H265Syntax out(bits, kept, slice.header);
  EXPECT_FALSE(H265Walk(slice, picture, in, out).Run());
  EXPECT_THAT(written.size(),
              AllOf(Gt(kMostH265Slice), Lt(kMostH265Slice + 10'000)));
}

// Whatever a list says, it is refused, or the slice that comes of it says the
// same: no other slice is ever made in silence.
TEST(H265SliceTest, WritesWhatAListSaysOrNothing) {
  std::mt19937 random(1);
  size_t taken = 0;
  size_t refused = 0;
  for (int slices = 0; slices < 300; ++slices) {
    H265ParameterSets::Slice slice = H265AnySlice(random);
    State state;
    state.Begin(slice);
    H265RandomElements elements(slice, state.picture.trees(), /*are_wild=*/true,
                                random);
    ElementsOut whole;
    ASSERT_TRUE(H265Walk(slice, state.picture, elements, whole).Run());
    for (int round = 0; round < 20; ++round) {
      std::vector<int32_t> list = whole.elements();
      const std::array<int32_t, 8> values = {
          0,    1,       -1,        static_cast<int32_t>(random() % 64),
          0xFF, 1 << 25, INT32_MIN, 1 << 26};
      // Its last is the padding.
      size_t at = round == 0 ? list.size() - 1 : random() % list.size();
      list[at] = values[random() % values.size()];
      ElementsIn in(list);
      std::vector<uint8_t> written;
      H264BitsOut bits(written);
      H265Syntax out(bits, state.kept, slice.header);
      state.Begin(slice);
      if (!H265Walk(slice, state.picture, in, out).Run()) {
        ++refused;
        continue;
      }
      ++taken;
      // As the walk understood them.
      ElementsIn again(list);
      ElementsOut meant;
      state.Begin(slice);
      ASSERT_TRUE(H265Walk(slice, state.picture, again, meant).Run());
      ElementsOut read =
          Elements({.slice = slice, .unit = {}, .payload = written}, state);
      ASSERT_TRUE(read.elements() == meant.elements())
          << "slice " << slices << ": element " << at << " is " << list[at];
    }
  }
  EXPECT_THAT(taken, Gt(100U));
  EXPECT_THAT(refused, Gt(100U));
}

// Of a picture that is one block of 8x8.
H265ParameterSets::Slice SmallSlice(H265SliceType type) {
  H265ParameterSets::Slice slice;
  slice.sequence.largest_transform = 3;
  slice.header.type = type;
  slice.header.is_first = true;
  if (type != H265SliceType::kI) {
    slice.header.references = {2, 2};
    slice.header.context_table = 1;
  }
  return slice;
}

// Whether the walk takes `elements`.
bool Takes(const H265ParameterSets::Slice &slice,
           const std::vector<int32_t> &elements) {
  ElementsIn in(elements);
  std::vector<uint8_t> written;
  H264BitsOut bits(written);
  State state;
  state.Begin(slice);
  H265Syntax out(bits, state.kept, slice.header);
  return H265Walk(slice, state.picture, in, out).Run();
}

// A record may be damaged, so a list may have anything.
TEST(H265SliceTest, RefusesElementsThatNoStreamHas) {
  H265ParameterSets::Slice p = SmallSlice(H265SliceType::kP);
  // Not skipped, not intra, whole, not merged, the second picture, motion, the
  // first predictor, no residual; the end, and the padding.
  EXPECT_TRUE(Takes(p, {0, 0, 0, 0, 1, 32767, -32768, 0, 0, 1, 0}));
  EXPECT_FALSE(Takes(p, {0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0}));
  EXPECT_FALSE(Takes(p, {0, 0, 0, 0, 1, 32768, 0, 0, 0, 1, 0}));
  EXPECT_FALSE(Takes(p, {0, 0, 0, 0, 1, 0, -32769, 0, 0, 1, 0}));
  // Not the last tree of the slice, but of the picture.
  EXPECT_FALSE(Takes(p, {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0}));
  // A shape for larger blocks.
  EXPECT_FALSE(Takes(p, {0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 0}));
  // Skipped, with a candidate.
  EXPECT_TRUE(Takes(p, {1, 4, 1, 0}));
  EXPECT_FALSE(Takes(p, {1, 5, 1, 0}));
  // Whole, another mode for luma, that for chroma, no chroma, luma.
  H265ParameterSets::Slice i = SmallSlice(H265SliceType::kI);
  auto with = [](int32_t mode, int32_t chroma, int32_t value) {
    std::vector<int32_t> elements = {0, 0, mode, chroma, 0, 0, 1, 0, value};
    elements.resize(elements.size() + 63);
    elements.insert(elements.end(), {1, 0});
    return elements;
  };
  EXPECT_TRUE(Takes(i, with(31, 4, kH265MostCoefficient)));
  EXPECT_TRUE(Takes(i, with(31, 4, INT16_MIN)));
  EXPECT_FALSE(Takes(i, with(32, 4, 1)));
  EXPECT_FALSE(Takes(i, with(31, 5, 1)));
  EXPECT_FALSE(Takes(i, with(31, 4, kH265MostCoefficient + 1)));
  EXPECT_FALSE(Takes(i, with(31, 4, INT16_MIN - 1)));
  EXPECT_FALSE(Takes(i, with(31, 4, 0)));
}

// Or a few bytes would cost as much as a large picture.
TEST(H265SliceTest, StopsWhereTheDataDoes) {
  for (H265SliceType type :
       {H265SliceType::kI, H265SliceType::kP, H265SliceType::kB}) {
    H265ParameterSets::Slice slice = SmallSlice(type);
    slice.sequence.width = 8192;
    slice.sequence.height = 4320;
    H265Picture picture;
    for (uint8_t byte = 0; byte < 255; ++byte) {
      const std::vector<uint8_t> data = {byte, 0x5A, 0x3C};
      H264BitsIn bits(data);
      H265KeptContexts kept;
      H265Syntax in(bits, kept, slice.header);
      ElementsOut out;
      ASSERT_TRUE(picture.Begin(slice));
      // Of a few the last bits say that the slice ends.
      H265Walk(slice, picture, in, out).Run();
      ASSERT_THAT(out.elements(), SizeIs(Lt(5000U)));
    }
  }
}

// Of damaged data the walk may take what is still a slice, but nothing may be
// read or written where it should not be. This also finds that in the headers.
TEST(H265SliceTest, SurvivesDamage) {
  std::mt19937 random(1);
  size_t refused = 0;
  for (std::string_view name :
       {"chroma_444", "slices", "slow", "tiles", "wavefronts", "wide"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                         ReadTestVideo(absl::StrCat("h265_", name, ".265")));
    for (int round = 0; round < 40; ++round) {
      H265ParameterSets sets;
      H265ParameterSets::Before before;
      H265SliceChecker checker;
      for (std::span<const uint8_t> bytes : UnitsOf(stream)) {
        ASSERT_OK_AND_ASSIGN(H265UnitHeader unit,
                             Present(ReadH265UnitHeader(bytes)));
        std::vector<uint8_t> payload =
            UnescapeNal(bytes.subspan(H265UnitHeader::kSize))
                .value_or(std::vector<uint8_t>());
        // The sets less often, or no slice could be read.
        if (unit.is_slice() || random() % 8 == 0) {
          size_t range = random() % 2 == 0
                             ? std::min(payload.size(), size_t{12})
                             : payload.size();
          payload[random() % range] ^= static_cast<uint8_t>(1U << random() % 8);
        }
        sets.Read(unit.type, payload);
        if (!unit.is_slice()) continue;
        std::optional<H265ParameterSets::Slice> slice =
            sets.ReadSlice(unit, payload, before);
        if (slice.has_value()) before.Show(unit, *slice);
        if (!slice.has_value() || !checker.Check(*slice, payload).has_value()) {
          ++refused;
        }
      }
    }
  }
  EXPECT_THAT(refused, Gt(1000U));
}

}  // namespace
}  // namespace refold
