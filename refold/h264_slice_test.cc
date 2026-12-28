// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_slice_data.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/h264_cavlc.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::IsSupersetOf;
using ::testing::Le;
using ::testing::Lt;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

struct TestSlice {
  // Nothing if the header could not be read.
  std::optional<H264ParameterSets::Slice> slice;
  std::vector<uint8_t> payload;
};

std::vector<TestSlice> SlicesOf(std::span<const uint8_t> stream) {
  H264ParameterSets sets;
  std::vector<TestSlice> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::optional<std::vector<uint8_t>> payload = UnescapeNal(unit.subspan(1));
    if (!payload.has_value()) {
      ADD_FAILURE() << "a unit that is not escaped as it should";
      continue;
    }
    uint32_t type = unit[0] & 31U;
    uint32_t reference = unit[0] >> 5 & 3U;
    sets.Read(type, *payload);
    if (type != 1 && type != 5) continue;
    slices.push_back({.slice = sets.ReadSlice(type, reference, *payload),
                      .payload = *payload});
  }
  return slices;
}

// All elements of a slice as a list of numbers: one side of a walk writes it,
// and another reads it.
class ElementsOut {
 public:
  bool Skipped(const H264Place &, uint32_t, bool value) { return Put(value); }
  bool EndOfSlice(const H264Place &, bool value) { return Put(value); }
  bool Transform8x8(const H264Place &, uint32_t, bool value) {
    if (value) has_8x8_ = true;
    ++transforms_;
    return Put(value);
  }
  uint8_t Type(const H264Place &, uint32_t, uint8_t value) {
    types_.insert(value);
    return Put(value);
  }
  bool OnlyFirst(const H264Place &, bool value) { return Put(value); }
  uint8_t QuarterType(const H264Place &, uint8_t value) {
    quarter_types_.insert(value);
    return Put(value);
  }
  uint32_t Reference(const H264Place &, uint32_t, uint32_t value) {
    most_reference_ = std::max(most_reference_, value);
    return Put(value);
  }
  int32_t Motion(const H264Place &, uint32_t, uint32_t, int32_t value) {
    return Put(value);
  }
  int8_t IntraMode(const H264Place &, int8_t value) { return Put(value); }
  uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t value) {
    return Put(value);
  }
  bool HasLuma(const H264Place &, uint32_t, bool value) { return Put(value); }
  uint8_t HasChroma(const H264Place &, uint32_t, uint32_t, uint8_t value) {
    return Put(value);
  }
  int32_t QuantizerChange(const H264Place &, bool, int32_t value) {
    return Put(value);
  }
  bool Coefficients(const H264Place &, H264Block, uint32_t, uint32_t,
                    std::span<int32_t> values) {
    for (int32_t value : values) {
      Put(value);
      largest_ = std::max(largest_, value);
    }
    return true;
  }
  uint8_t Padding(uint8_t value) { return Put(value); }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t sample : samples) Put(sample);
  }

  const std::vector<int32_t> &elements() const { return elements_; }
  const std::set<int> &types() const { return types_; }
  const std::set<int> &quarter_types() const { return quarter_types_; }
  bool has_8x8() const { return has_8x8_; }
  // How many macroblocks could have had it.
  uint32_t transforms() const { return transforms_; }
  uint32_t most_reference() const { return most_reference_; }
  int32_t largest() const { return largest_; }

 private:
  template <class Value>
  Value Put(Value value) {
    elements_.push_back(static_cast<int32_t>(value));
    return value;
  }

  std::vector<int32_t> elements_;
  std::set<int> types_;
  std::set<int> quarter_types_;
  bool has_8x8_ = false;
  uint32_t transforms_ = 0;
  uint32_t most_reference_ = 0;
  int32_t largest_ = 0;
};

class ElementsIn {
 public:
  explicit ElementsIn(std::span<const int32_t> elements)
      : elements_(elements) {}
  bool ok() const { return true; }
  bool at_end() const { return elements_.empty(); }

  bool Skipped(const H264Place &, uint32_t, bool) { return Take() != 0; }
  bool EndOfSlice(const H264Place &, bool) { return Take() != 0; }
  bool Transform8x8(const H264Place &, uint32_t, bool) { return Take() != 0; }
  uint8_t Type(const H264Place &, uint32_t, uint8_t) {
    return static_cast<uint8_t>(Take());
  }
  bool OnlyFirst(const H264Place &, bool) { return Take() != 0; }
  uint8_t QuarterType(const H264Place &, uint8_t) {
    return static_cast<uint8_t>(Take());
  }
  uint32_t Reference(const H264Place &, uint32_t, uint32_t) {
    return static_cast<uint32_t>(Take());
  }
  int32_t Motion(const H264Place &, uint32_t, uint32_t, int32_t) {
    return Take();
  }
  int8_t IntraMode(const H264Place &, int8_t) {
    return static_cast<int8_t>(Take());
  }
  uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t) {
    return static_cast<uint8_t>(Take());
  }
  bool HasLuma(const H264Place &, uint32_t, bool) { return Take() != 0; }
  uint8_t HasChroma(const H264Place &, uint32_t, uint32_t, uint8_t) {
    return static_cast<uint8_t>(Take());
  }
  int32_t QuantizerChange(const H264Place &, bool, int32_t) { return Take(); }
  bool Coefficients(const H264Place &, H264Block, uint32_t, uint32_t,
                    std::span<int32_t> values) {
    bool has_any = false;
    for (int32_t &value : values) {
      value = Take();
      has_any |= value != 0;
    }
    return has_any;
  }
  uint8_t Padding(uint8_t) { return static_cast<uint8_t>(Take()); }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t &sample : samples) sample = static_cast<uint8_t>(Take());
  }

 private:
  int32_t Take() {
    if (elements_.empty()) return 0;
    int32_t element = elements_.front();
    elements_ = elements_.subspan(1);
    return element;
  }

  std::span<const int32_t> elements_;
};

// What stands before the data.
std::vector<uint8_t> HeaderOf(const TestSlice &test) {
  std::span<const uint8_t> header =
      std::span(test.payload).first(H264HeaderSize(test.slice->header));
  std::vector<uint8_t> bytes(header.begin(), header.end());
  ClearH264Data(*test.slice, bytes);
  return bytes;
}

// What the walk finds in `test`.
ElementsOut Elements(const TestSlice &test) {
  ElementsOut out;
  EXPECT_TRUE(ReadH264Slice(*test.slice, test.payload, out).is_slice);
  return out;
}

class H264StreamTest : public ::testing::TestWithParam<std::string> {};

TEST_P(H264StreamTest, EachSliceComesBack) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  std::vector<TestSlice> slices = SlicesOf(stream);
  ASSERT_THAT(slices, SizeIs(Gt(29U)));
  for (const TestSlice &test : slices) {
    ASSERT_TRUE(test.slice.has_value());
    ASSERT_TRUE(CanWalkH264Slice(*test.slice));
    EXPECT_THAT(CheckH264Slice(*test.slice, test.payload),
                Optional(Eq(test.payload.size())));
  }
}

// The way back begins with nothing but the headers and the list.
TEST_P(H264StreamTest, EachSliceComesBackFromAListOfItsElements) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  for (const TestSlice &test : SlicesOf(stream)) {
    ASSERT_TRUE(test.slice.has_value());
    ElementsOut list = Elements(test);
    ElementsIn in(list.elements());
    std::vector<uint8_t> written = HeaderOf(test);
    ASSERT_TRUE(WriteH264Slice(*test.slice, in, written));
    EXPECT_TRUE(in.at_end());
    EXPECT_TRUE(written == test.payload);
  }
}

INSTANTIATE_TEST_SUITE_P(Streams, H264StreamTest,
                         ::testing::Values("high", "intra", "main", "fine",
                                           "slices", "temporal", "ten_bits",
                                           "chroma_422", "mono", "cavlc",
                                           "random_cavlc", "random_cavlc_deep",
                                           "cavlc_mono"),
                         [](const auto &test) { return test.param; });

// So that the tests above are of all that the walk knows.
TEST(H264SliceTest, TheStreamsHaveEachKindOfElement) {
  std::set<int> types_of_i;
  std::set<int> types_of_p;
  std::set<int> types_of_b;
  std::set<int> quarters_of_p;
  std::set<int> quarters_of_b;
  bool has_8x8 = false;
  uint32_t most_reference = 0;
  int32_t largest = 0;
  for (std::string_view name :
       {"high", "intra", "main", "fine", "slices", "temporal"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    for (const TestSlice &test : SlicesOf(stream)) {
      ASSERT_TRUE(test.slice.has_value());
      ElementsOut list = Elements(test);
      H264SliceType type = test.slice->header.type;
      (type == H264SliceType::kI   ? types_of_i
       : type == H264SliceType::kP ? types_of_p
                                   : types_of_b)
          .insert(list.types().begin(), list.types().end());
      (type == H264SliceType::kP ? quarters_of_p : quarters_of_b)
          .insert(list.quarter_types().begin(), list.quarter_types().end());
      has_8x8 |= list.has_8x8();
      most_reference = std::max(most_reference, list.most_reference());
      largest = std::max(largest, list.largest());
    }
  }
  EXPECT_THAT(types_of_i, IsSupersetOf({int{kH264Intra}, int{kH264Samples}}));
  EXPECT_THAT(types_of_i, SizeIs(Gt(8U)));
  EXPECT_THAT(types_of_p, IsSupersetOf({0, 1, 2, 3, int{kH264Intra}}));
  for (int type = 0; type <= 22; ++type) {
    EXPECT_THAT(types_of_b, Contains(type));
  }
  EXPECT_THAT(quarters_of_p, IsSupersetOf({0, 1, 2, 3}));
  EXPECT_THAT(quarters_of_b, IsSupersetOf({0, 1, 2, 3}));
  EXPECT_TRUE(has_8x8);
  EXPECT_THAT(most_reference, Gt(2U));
  // More than what is coded in unary.
  EXPECT_THAT(largest, Gt(100));
}

TEST(H264SliceTest, LeavesWhatItDoesNotKnow) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       ReadTestVideo("field_pairs"));
  std::vector<TestSlice> slices = SlicesOf(stream);
  ASSERT_THAT(slices, SizeIs(Gt(29U)));
  for (const TestSlice &test : slices) {
    ASSERT_TRUE(test.slice.has_value());
    EXPECT_FALSE(CanWalkH264Slice(*test.slice));
    EXPECT_THAT(CheckH264Slice(*test.slice, test.payload), Eq(std::nullopt));
  }
}

// One of CAVLC may end after any macroblock, so there what is left may be one.
TEST(H264SliceTest, RefusesASliceThatIsCut) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  std::vector<TestSlice> slices = SlicesOf(stream);
  const TestSlice &test = slices.front();
  for (size_t size = 0; size < test.payload.size(); size += 7) {
    EXPECT_THAT(
        CheckH264Slice(*test.slice, std::span(test.payload).first(size)),
        Eq(std::nullopt));
  }
}

class H264BeginningTest : public ::testing::TestWithParam<std::string> {};
INSTANTIATE_TEST_SUITE_P(Streams, H264BeginningTest,
                         ::testing::Values("high", "cavlc"),
                         [](const auto &test) { return test.param; });

TEST_P(H264BeginningTest, MayGoOn) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  std::vector<TestSlice> slices = SlicesOf(stream);
  TestSlice &test = slices.front();
  size_t whole = test.payload.size();
  for (size_t size = 0; size < whole; size += 7) {
    H264SliceBeginning beginning =
        LookAtH264Slice(*test.slice, std::span(test.payload).first(size));
    EXPECT_TRUE(beginning.may_go_on);
    EXPECT_THAT(beginning.read, Le(size));
  }
  // It has ended, so only zeros may come.
  test.payload.resize(whole + 100);
  H264SliceBeginning beginning = LookAtH264Slice(*test.slice, test.payload);
  EXPECT_TRUE(beginning.may_go_on);
  EXPECT_THAT(beginning.read, Eq(whole));
  test.payload.back() = 1;
  beginning = LookAtH264Slice(*test.slice, test.payload);
  EXPECT_FALSE(beginning.may_go_on);
  EXPECT_THAT(beginning.read, Eq(whole));
}

TEST_P(H264BeginningTest, OfNoSliceIsFoundOutEarly) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(GetParam()));
  std::vector<TestSlice> slices = SlicesOf(stream);
  TestSlice &test = slices.front();
  std::mt19937 random(1);
  size_t start = (test.slice->header.data_bit + 7) / 8;
  test.payload.resize(1'000'000);
  for (int round = 0; round < 10; ++round) {
    for (uint8_t &byte : std::span(test.payload).subspan(start)) {
      byte = static_cast<uint8_t>(random());
    }
    H264SliceBeginning beginning = LookAtH264Slice(*test.slice, test.payload);
    EXPECT_FALSE(beginning.may_go_on);
    EXPECT_THAT(beginning.read, AllOf(Gt(start), Lt(200'000U)));
  }
}

TEST(H264SliceTest, NoSliceOfAKindThatIsNotKnownMayGoOn) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       ReadTestVideo("field_pairs"));
  std::vector<TestSlice> slices = SlicesOf(stream);
  const TestSlice &test = slices.front();
  EXPECT_FALSE(LookAtH264Slice(*test.slice, test.payload).may_go_on);
}

// Whatever a list says, it is refused, or the slice that comes of it says the
// same: no other slice is ever made in silence.
TEST(H264SliceTest, WritesWhatAListSaysOrNothing) {
  std::mt19937 random(1);
  size_t taken = 0;
  size_t refused = 0;
  for (std::string_view name : {"high", "intra", "fine", "chroma_422",
                                "cavlc", "random_cavlc"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    for (const TestSlice &test : SlicesOf(stream)) {
      ASSERT_TRUE(test.slice.has_value());
      const std::vector<int32_t> whole = Elements(test).elements();
      for (int round = 0; round < 20; ++round) {
        std::vector<int32_t> list = whole;
        const std::array<int32_t, 8> values = {
            0,    1,       -1,        static_cast<int32_t>(random() % 64),
            0xFF, 1 << 25, INT32_MIN, 1 << 26};
        // Its last is the padding.
        size_t at = round == 0 ? list.size() - 1 : random() % list.size();
        list[at] = values[random() % values.size()];
        ElementsIn in(list);
        std::vector<uint8_t> written = HeaderOf(test);
        if (!WriteH264Slice(*test.slice, in, written)) {
          ++refused;
          continue;
        }
        ++taken;
        // As the walk understood them.
        ElementsIn again(list);
        ElementsOut meant;
        ASSERT_TRUE(H264Walk(*test.slice, again, meant).Run());
        ElementsOut read;
        ASSERT_TRUE(ReadH264Slice(*test.slice, written, read).is_slice);
        ASSERT_TRUE(read.elements() == meant.elements())
            << name << ": element " << at << " is " << list[at];
      }
    }
  }
  EXPECT_THAT(taken, Gt(100U));
  EXPECT_THAT(refused, Gt(100U));
}

H264ParameterSets::Slice PlainSlice(H264SliceType type) {
  H264ParameterSets::Slice slice;
  slice.sequence.width = 20;
  slice.sequence.height = 10;
  slice.parameters.has_cabac = true;
  slice.header.type = type;
  if (type != H264SliceType::kI) {
    slice.header.references = {2, 2};
    slice.header.context_table = 1;
  }
  return slice;
}

// Whether the walk takes `elements`.
bool Takes(const H264ParameterSets::Slice &slice,
           const std::vector<int32_t> &elements) {
  ElementsIn in(elements);
  std::vector<uint8_t> written;
  H264BitsOut bits(written);
  H264Syntax out(bits, slice.header);
  return H264Walk(slice, in, out).Run();
}

// A record may be damaged, so a list may have anything.
TEST(H264SliceTest, RefusesElementsThatNoStreamHas) {
  H264ParameterSets::Slice p = PlainSlice(H264SliceType::kP);
  // Not skipped, one part, the second picture, motion, no coefficients.
  EXPECT_TRUE(Takes(p, {0, 0, 1, 32767, -32768, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(p, {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(p, {0, 0, 1, 32768, 0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(p, {0, 0, 1, INT32_MIN, 0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(p, {0, 0, 1, 0, 0, 0, 0, 0, 0, 3, 1}));
  for (int32_t type : {4, 5, 22, 31, 58, 60, 255}) {
    EXPECT_FALSE(Takes(p, {0, type, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
  }
  EXPECT_FALSE(Takes(p, {0, 3, 4, 0, 0, 0}));
  H264ParameterSets::Slice b = PlainSlice(H264SliceType::kB);
  EXPECT_FALSE(Takes(b, {0, 23}));
  EXPECT_FALSE(Takes(b, {0, 22, 13}));
  H264ParameterSets::Slice i = PlainSlice(H264SliceType::kI);
  EXPECT_FALSE(Takes(i, {0}));
  // One mode for all, that of chroma, the quantizer, a coefficient.
  EXPECT_TRUE(Takes(
      i,
      {33, 3, 100, kH264MostCoefficient, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
       0,  0, 1}));
  EXPECT_FALSE(
      Takes(i, {33, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(i, {33, 0, INT32_MIN, 0, 0, 0, 0, 0, 0, 0,
                         0,  0, 0,         0, 0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(i, {33, 0, 0, INT32_MIN, 0, 0, 0, 0, 0, 0,
                         0,  0, 0, 0,         0, 0, 0, 0, 0, 1}));
  EXPECT_FALSE(Takes(i, {33, 0, 0, kH264MostCoefficient + 1,
                         0,  0, 0, 0,
                         0,  0, 0, 0,
                         0,  0, 0, 0,
                         0,  0, 0, 1}));
  // An 8x8 block that should have coefficients, with none and with one.
  H264ParameterSets::Slice i_8x8 = i;
  i_8x8.parameters.has_8x8 = true;
  std::vector<int32_t> block = {32, 1, -1, -1, -1, -1, 0, 1, 0, 0, 0, 0, 0};
  size_t first = block.size();
  block.resize(first + 64);
  block.insert(block.end(), {1, 0});
  EXPECT_FALSE(Takes(i_8x8, block));
  block[first + 63] = 1;
  EXPECT_TRUE(Takes(i_8x8, block));
  // A mode for each block: 8 is none.
  std::vector<int32_t> modes(20, -1);
  modes[0] = kH264Intra;
  modes[16] = 8;
  EXPECT_FALSE(Takes(i, modes));
}

// Of a macroblock of B with luma (7.3.5).
TEST(H264SliceTest, AsksForThe8x8TransformWhereItMayBe) {
  struct Case {
    // Its type, and those of its quarters.
    std::vector<int32_t> types;
    bool with_direct_8x8;
    bool without;
  };
  const std::vector<Case> cases = {
      {{0}, true, false},
      {{22, 0, 0, 0, 0}, true, false},
      {{22, 0, 0, 0, 1}, true, false},
      {{22, 1, 2, 3, 1}, true, true},
      {{22, 1, 2, 3, 4}, false, false},
      {{22, 1, 2, 3, 12}, false, false},
  };
  H264ParameterSets::Slice slice = PlainSlice(H264SliceType::kB);
  slice.parameters.has_8x8 = true;
  slice.sequence.width = 1;
  slice.sequence.height = 1;
  slice.header.references = {1, 1};
  for (const Case &test : cases) {
    for (bool direct_8x8 : {false, true}) {
      slice.sequence.direct_8x8 = direct_8x8;
      std::vector<int32_t> elements = {0};
      elements.insert(elements.end(), test.types.begin(), test.types.end());
      // Two for each vector: each of these quarters has one, or 2 or 8.
      static constexpr std::array<size_t, 13> kVectors = {0, 1, 1, 2, 2, 2, 2,
                                                          2, 4, 4, 4, 4, 8};
      for (size_t i = 1; i < test.types.size(); ++i) {
        elements.resize(elements.size() +
                        2 * kVectors[static_cast<size_t>(test.types[i])]);
      }
      elements.push_back(1);  // the first quarter has luma
      ElementsIn in(elements);
      ElementsOut out;
      H264Walk(slice, in, out).Run();
      EXPECT_THAT(
          out.transforms(),
          Eq((direct_8x8 ? test.with_direct_8x8 : test.without) ? 1U : 0U))
          << test.types.size() << " " << test.types.back() << " " << direct_8x8;
    }
  }
}

// Or a few bytes would cost as much as a large picture.
TEST(H264SliceTest, StopsWhereTheDataDoes) {
  for (H264SliceType type :
       {H264SliceType::kI, H264SliceType::kP, H264SliceType::kB}) {
    H264ParameterSets::Slice slice = PlainSlice(type);
    slice.sequence.width = 512;
    slice.sequence.height = 272;
    for (uint8_t byte = 0; byte < 255; ++byte) {
      const std::vector<uint8_t> data = {byte, 0x5A, 0x3C};
      H264BitsIn bits(data);
      H264Syntax in(bits, slice.header);
      ElementsOut out;
      // Of a few the last bits say that the slice ends.
      H264Walk(slice, in, out).Run();
      ASSERT_THAT(out.elements(), SizeIs(Lt(5000U)));
    }
  }
}

TEST(H264SliceTest, RefusesANumberThatIsTooLong) {
  H264SliceHeader header = PlainSlice(H264SliceType::kP).header;
  for (int32_t motion : {1 << 24, 1 << 27}) {
    std::vector<uint8_t> data;
    H264BitsOut bits_out(data);
    H264Syntax out(bits_out, header);
    out.Motion({}, 0, 0, motion);
    out.EndOfSlice({}, true);
    H264BitsIn bits_in(data);
    H264Syntax in(bits_in, header);
    bool is_short = motion == 1 << 24;
    EXPECT_THAT(in.Motion({}, 0, 0, 0) == motion, Eq(is_short));
    EXPECT_THAT(in.ok(), Eq(is_short));
  }
}

// Where many coefficients are expected, 6 bits say how many there are and how
// many ones, and some say more ones than there are coefficients. Those would be
// written as other bits. A test, as crux takes no more than some steps of what
// reads a block.
TEST(H264SliceTest, RefusesMoreOnesThanCoefficients) {
  H264ParameterSets::Slice slice = PlainSlice(H264SliceType::kI);
  // One with samples counts as having 16 in each block.
  const H264Macroblock samples = {.type = kH264Samples};
  const H264Macroblock now;
  for (uint32_t code = 0; code < 64; ++code) {
    std::vector<uint8_t> data(40, 0xFF);
    data[0] = static_cast<uint8_t>(code << 2 | 3);
    CavlcBitsIn bits(data, 0);
    H264Cavlc in(bits, slice);
    H264Levels levels;
    in.Levels({.now = &now, .left = &samples, .above = &samples},
              H264Block::kLumaDc, 0, 4, levels);
    EXPECT_THAT(in.ok(), Eq(code == 3 || code % 4 <= code / 4 + 1)) << code;
  }
}

// Of damaged data the walk may take what is still a slice, but nothing may be
// read or written where it should not be. This also finds that in the headers.
TEST(H264SliceTest, SurvivesDamage) {
  std::mt19937 random(1);
  size_t refused = 0;
  for (std::string_view name : {"high", "fine", "slices", "chroma_422",
                                "random_cavlc"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
    for (int round = 0; round < 40; ++round) {
      std::vector<uint8_t> damaged = stream;
      H264ParameterSets sets;
      for (std::span<const uint8_t> unit : UnitsOf(stream)) {
        std::vector<uint8_t> payload =
            UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
        uint32_t type = unit[0] & 31U;
        // The sets less often, or no slice could be read.
        if (type == 1 || type == 5 || random() % 8 == 0) {
          size_t range = random() % 2 == 0
                             ? std::min(payload.size(), size_t{12})
                             : payload.size();
          payload[random() % range] ^= static_cast<uint8_t>(1U << random() % 8);
        }
        sets.Read(type, payload);
        if (type != 1 && type != 5) continue;
        std::optional<H264ParameterSets::Slice> slice =
            sets.ReadSlice(type, unit[0] >> 5 & 3U, payload);
        if (!slice.has_value() ||
            !CheckH264Slice(*slice, payload).has_value()) {
          ++refused;
        }
      }
    }
  }
  EXPECT_THAT(refused, Gt(500U));
}

}  // namespace
}  // namespace refold
