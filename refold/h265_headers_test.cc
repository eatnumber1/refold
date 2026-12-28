// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_headers.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/answers.h"
#include "refold/testonly/h265_payloads.h"
#include "refold/testonly/h265_random_slices.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Ge;
using ::testing::Optional;

// A slice of one refers to no picture.
constexpr uint32_t kIdr = 20;

H265ParameterSets SetsOf(const H265ParameterSets::Slice &slice,
                         const H265Extras &extras = {}) {
  H265ParameterSets sets;
  sets.Read(kH265SequenceSet, H265SequencePayload(slice.sequence, 0, extras));
  sets.Read(kH265PictureSet,
            H265ParametersPayload(slice.parameters, 0, extras));
  return sets;
}

// What is read of `slice` when it is written with its sets.
std::optional<H265ParameterSets::Slice> ReadBack(
    const H265ParameterSets::Slice &slice, const H265SlicePlace &place = {},
    const H265Extras &extras = {}) {
  return SetsOf(slice, extras)
      .ReadSlice({.type = place.unit_type}, H265SliceBeginningOf(slice, place),
                 {});
}

TEST(H265HeadersTest, ReadsWhatIsWritten) {
  std::mt19937 random(1);
  for (int round = 0; round < 3000; ++round) {
    H265ParameterSets::Slice slice = H265AnySlice(random);
    H265SlicePlace place = H265AnyPlace(slice, random);
    if (slice.parameters.has_wavefronts || slice.parameters.has_tiles) {
      slice.header.part_sizes = static_cast<uint32_t>(
          random() %
          (slice.sequence.tree_columns() * slice.sequence.tree_rows() + 1));
      if (slice.header.part_sizes > 0) {
        slice.header.part_size_bits = static_cast<uint32_t>(1 + random() % 32);
      }
    }
    H265Extras extras = {.layers = static_cast<uint32_t>(random() % 7),
                         .has_all = random() % 2 == 0};
    ASSERT_OK_AND_ASSIGN(H265ParameterSets::Slice read,
                         Present(ReadBack(slice, place, extras)));
    EXPECT_TRUE(read.sequence == slice.sequence) << "round " << round;
    EXPECT_TRUE(read.parameters == slice.parameters) << "round " << round;
    EXPECT_THAT(read.header.data,
                Eq(H265SliceBeginningOf(slice, place).size()));
    // What the test does not know beforehand.
    slice.header.data = read.header.data;
    slice.header.part_sizes_at = read.header.part_sizes_at;
    slice.header.order = read.header.order;
    EXPECT_TRUE(read.header == slice.header) << "round " << round;
  }
}

// What differs in one thing from a slice that can be read.
TEST(H265HeadersTest, RefusesWhatTheWalkDoesNotKnow) {
  auto can_read = [](auto change) {
    H265ParameterSets::Slice slice;
    slice.header.is_first = true;
    change(slice);
    return ReadBack(slice, {.unit_type = kIdr}).has_value();
  };
  using Slice = H265ParameterSets::Slice;
  EXPECT_TRUE(can_read([](Slice &) {}));
  // Extensions that change what is coded.
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.is_unknown = true; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.parameters.is_unknown = true; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.chroma = 4; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.width = 0; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.height = 16'896; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.width = 8192;
    s.sequence.height = 8192;
  }));
  // The smallest blocks would reach out of the picture.
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.width = 12; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.width = 32;
    s.sequence.height = 40;
    s.sequence.smallest_coding = 4;
  }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.luma_bits = 17; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.order_bits = 17; }));
  // Trees of 8x8 and of 128x128, and transforms that do not fit.
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.tree = 3; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.smallest_coding = 6;
    s.sequence.tree = 7;
  }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.smallest_transform = 3; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.tree = 6;
    s.sequence.largest_transform = 6;
  }));
  EXPECT_FALSE(can_read([](Slice &s) { s.sequence.intra_depth = 5; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.has_samples = true;
    s.sequence.largest_samples = 6;
  }));
  EXPECT_FALSE(
      can_read([](Slice &s) { s.sequence.reference_sets.resize(65); }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.reference_sets.resize(1);
    s.sequence.reference_sets[0].before.resize(17);
  }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.sequence.has_long_term = true;
    s.sequence.long_term.resize(33);
  }));
  EXPECT_FALSE(can_read([](Slice &s) { s.parameters.references[1] = 17; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.parameters.quantizer = 52; }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.parameters.has_tiles = true;
    s.parameters.tile_columns = 21;
  }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.parameters.may_skip_transform = true;
    s.parameters.largest_skipped_transform = 6;
  }));
  EXPECT_FALSE(can_read([](Slice &s) {
    s.parameters.has_chroma_quantizers = true;
    s.parameters.chroma_quantizers = 7;
  }));
  // Slices of other kinds, and what a header may not say.
  EXPECT_FALSE(can_read(
      [](Slice &s) { s.header.type = static_cast<H265SliceType>(3); }));
  EXPECT_FALSE(can_read([](Slice &s) { s.header.quantizer = 52; }));
  EXPECT_FALSE(can_read([](Slice &s) { s.header.quantizer = -1; }));
  EXPECT_TRUE(can_read([](Slice &s) {
    s.sequence.luma_bits = 10;
    s.header.quantizer = -12;
  }));
  auto as_p = [](Slice &s) {
    s.header.type = H265SliceType::kP;
    s.header.references = {1, 0};
    s.header.context_table = 1;
  };
  EXPECT_TRUE(can_read(as_p));
  EXPECT_FALSE(can_read([&](Slice &s) {
    as_p(s);
    s.header.references = {17, 0};
  }));
  EXPECT_FALSE(can_read([&](Slice &s) {
    as_p(s);
    s.header.merge_candidates = 0;
  }));
  // More parts than there are blocks, and sizes that are too large.
  for (auto [count, bits] :
       {std::pair(1U, 32U), std::pair(2U, 32U), std::pair(1U, 33U)}) {
    EXPECT_EQ(can_read([&](Slice &s) {
                s.parameters.has_wavefronts = true;
                s.header.part_sizes = count;
                s.header.part_size_bits = bits;
              }),
              count == 1 && bits == 32);
  }
  // Only the first block is that of the first segment.
  for (uint32_t address : {0U, 1U, 5U, 6U}) {
    EXPECT_EQ(can_read([&](Slice &s) {
                s.sequence.width = 48;
                s.sequence.height = 32;
                s.header.is_first = false;
                s.header.address = address;
              }),
              address == 1 || address == 5);
  }
}

// So that no slice is read by a set that is not its own any more.
TEST(H265HeadersTest, ForgetsASetWhoseSuccessorItCannotRead) {
  H265ParameterSets::Slice slice;
  slice.header.is_first = true;
  std::vector<uint8_t> payload =
      H265SliceBeginningOf(slice, {.unit_type = kIdr});
  H265ParameterSets sets = SetsOf(slice);
  EXPECT_TRUE(sets.ReadSlice({.type = kIdr}, payload, {}).has_value());
  H265ParameterSets others = SetsOf(slice);
  slice.sequence.width = 0;
  sets.Read(kH265SequenceSet, H265SequencePayload(slice.sequence));
  EXPECT_FALSE(sets.ReadSlice({.type = kIdr}, payload, {}).has_value());
  sets.Take(others);
  EXPECT_TRUE(sets.ReadSlice({.type = kIdr}, payload, {}).has_value());
  slice.parameters.quantizer = 52;
  sets.Read(kH265PictureSet, H265ParametersPayload(slice.parameters));
  EXPECT_FALSE(sets.ReadSlice({.type = kIdr}, payload, {}).has_value());
}

TEST(H265HeadersTest, KnowsTheIdsOfSets) {
  auto sequence = [](uint32_t id) {
    return H265ParameterSets::IdOf(kH265SequenceSet,
                                   H265SequencePayload(H265Sequence(), id));
  };
  EXPECT_THAT(sequence(15), Optional(Eq(15U)));
  EXPECT_THAT(sequence(16), Eq(std::nullopt));
  auto picture = [](uint32_t id) {
    return H265ParameterSets::IdOf(kH265PictureSet,
                                   H265ParametersPayload(H265Parameters(), id));
  };
  EXPECT_THAT(picture(63), Optional(Eq(63U)));
  EXPECT_THAT(picture(64), Eq(std::nullopt));
  EXPECT_THAT(H265ParameterSets::IdOf(32, H265VideoPayload()),
              Eq(std::nullopt));
  EXPECT_THAT(H265ParameterSets::IdOf(kH265SequenceSet, {}), Eq(std::nullopt));
}

// Each byte less than there should be is found out, or it was only the end of
// what nobody needs.
TEST(H265HeadersTest, SetsAndHeadersMayBeCut) {
  std::mt19937 random(1);
  for (int round = 0; round < 100; ++round) {
    H265ParameterSets::Slice slice = H265AnySlice(random);
    H265SlicePlace place = H265AnyPlace(slice, random);
    H265UnitHeader unit = {.type = place.unit_type};
    std::vector<uint8_t> payload = H265SliceBeginningOf(slice, place);
    H265Extras extras = {.layers = 6, .has_all = true};
    H265ParameterSets sets = SetsOf(slice, extras);
    ASSERT_TRUE(sets.ReadSlice(unit, payload, {}).has_value());
    for (size_t size = 0; size < payload.size(); ++size) {
      EXPECT_FALSE(
          sets.ReadSlice(unit, std::span(payload).first(size), {}).has_value());
    }
    for (auto [type, set] :
         {std::pair(kH265SequenceSet,
                    H265SequencePayload(slice.sequence, 0, extras)),
          std::pair(kH265PictureSet,
                    H265ParametersPayload(slice.parameters, 0, extras))}) {
      // Of a shorter one not even the id may be left, and then the last stays.
      for (size_t size = type == kH265PictureSet ? 2 : 64; size < set.size();
           ++size) {
        H265ParameterSets cut = SetsOf(slice, extras);
        cut.Read(type, std::span(set).first(size));
        std::optional<H265ParameterSets::Slice> read =
            cut.ReadSlice(unit, payload, {});
        if (!read.has_value()) continue;
        EXPECT_THAT(size, Ge(set.size() - 12));
        EXPECT_TRUE(read->sequence == slice.sequence &&
                    read->parameters == slice.parameters);
      }
    }
  }
}

TEST(H265HeadersTest, ReadsTheHeadersOfUnits) {
  for (const std::vector<uint8_t> &none :
       {std::vector<uint8_t>(), std::vector<uint8_t>{2},
        std::vector<uint8_t>{0x82, 1}, std::vector<uint8_t>{2, 0}}) {
    EXPECT_FALSE(ReadH265UnitHeader(none).has_value());
  }
  const std::vector<uint8_t> bytes = {0x43, 0x0B, 7};
  ASSERT_OK_AND_ASSIGN(H265UnitHeader unit, Present(ReadH265UnitHeader(bytes)));
  EXPECT_THAT(unit.type, Eq(kH265SequenceSet));
  EXPECT_THAT(unit.layer, Eq(33U));
  EXPECT_THAT(unit.temporal, Eq(2U));
}

// A slice of another layer, or a unit that is no slice, has none.
TEST(H265HeadersTest, ReadsOnlySlicesOfTheFirstLayer) {
  H265ParameterSets::Slice slice;
  slice.header.is_first = true;
  H265ParameterSets sets = SetsOf(slice);
  std::vector<uint8_t> payload =
      H265SliceBeginningOf(slice, {.unit_type = kIdr});
  EXPECT_TRUE(sets.ReadSlice({.type = kIdr}, payload, {}).has_value());
  EXPECT_FALSE(
      sets.ReadSlice({.type = kIdr, .layer = 1}, payload, {}).has_value());
  EXPECT_FALSE(sets.ReadSlice({.type = 10}, payload, {}).has_value());
  EXPECT_FALSE(
      H265ParameterSets().ReadSlice({.type = kIdr}, payload, {}).has_value());
}

// A stream says only the low bits of a picture's order.
TEST(H265HeadersTest, CountsTheOrderOfPictures) {
  H265ParameterSets::Slice slice;
  slice.header.is_first = true;
  H265ParameterSets sets = SetsOf(slice);
  H265ParameterSets::Before before;
  struct Picture {
    H265UnitHeader unit;
    uint32_t low;
    int32_t order;
  };
  const std::vector<Picture> pictures = {
      {.unit = {.type = 20}, .low = 0, .order = 0},
      {.unit = {.type = 1}, .low = 7, .order = 7},
      {.unit = {.type = 1}, .low = 14, .order = 14},
      {.unit = {.type = 1}, .low = 5, .order = 21},
      // No later one counts from one that may be left out, or from one of
      // another layer of time.
      {.unit = {.type = 0}, .low = 12, .order = 28},
      {.unit = {.type = 8}, .low = 12, .order = 28},
      {.unit = {.type = 1, .temporal = 1}, .low = 12, .order = 28},
      {.unit = {.type = 1}, .low = 14, .order = 14},
      {.unit = {.type = 1}, .low = 1, .order = 17},
      {.unit = {.type = 1}, .low = 10, .order = 10},
      {.unit = {.type = 1}, .low = 1, .order = 17},
      {.unit = {.type = 20}, .low = 0, .order = 0},
      {.unit = {.type = 1}, .low = 15, .order = -1},
  };
  for (const Picture &picture : pictures) {
    H265SlicePlace place = {.unit_type = picture.unit.type,
                            .order = picture.low,
                            .own_set = H265ReferenceSet()};
    ASSERT_OK_AND_ASSIGN(
        H265ParameterSets::Slice read,
        Present(sets.ReadSlice(picture.unit, H265SliceBeginningOf(slice, place),
                               before)));
    EXPECT_THAT(read.header.order, Eq(picture.order));
    before.Show(picture.unit, read);
  }
}

// It has the header of the one before, but for where it is.
TEST(H265HeadersTest, ReadsSegmentsThatDependOnOthers) {
  H265ParameterSets::Slice slice;
  slice.sequence.width = 64;
  slice.sequence.height = 64;
  slice.parameters.has_dependent_slices = true;
  slice.header.is_first = true;
  slice.header.quantizer = 33;
  H265SlicePlace place = {.unit_type = kIdr};
  H265UnitHeader unit = {.type = kIdr};
  H265ParameterSets sets = SetsOf(slice);
  H265ParameterSets::Before before;
  ASSERT_OK_AND_ASSIGN(H265ParameterSets::Slice first,
                       Present(sets.ReadSlice(
                           unit, H265SliceBeginningOf(slice, place), before)));

  slice.header.is_first = false;
  slice.header.is_dependent = true;
  slice.header.address = 5;
  std::vector<uint8_t> payload = H265SliceBeginningOf(slice, place);
  EXPECT_FALSE(sets.ReadSlice(unit, payload, before).has_value());
  before.Show(unit, first);
  ASSERT_OK_AND_ASSIGN(H265ParameterSets::Slice next,
                       Present(sets.ReadSlice(unit, payload, before)));
  slice.header.data = next.header.data;
  EXPECT_TRUE(next.header == slice.header);
  // But not once its set is another, which may not let it have the same.
  H265ParameterSets others = sets;
  slice.parameters.quantizer = 20;
  others.Read(kH265PictureSet, H265ParametersPayload(slice.parameters));
  EXPECT_FALSE(others.ReadSlice(unit, payload, before).has_value());
  others = sets;
  slice.sequence.has_offsets = true;
  others.Read(kH265SequenceSet, H265SequencePayload(slice.sequence));
  EXPECT_FALSE(others.ReadSlice(unit, payload, before).has_value());
  // And not that of a slice with another set.
  sets.Read(kH265PictureSet, H265ParametersPayload(slice.parameters, 1));
  slice.header.picture_set = 1;
  payload = H265SliceBeginningOf(slice, place);
  EXPECT_FALSE(sets.ReadSlice(unit, payload, before).has_value());
}

// A set may be said by how it differs from another: the slice has then one
// picture more to refer to, which the order of its lists shows.
TEST(H265HeadersTest, ReadsASetThatGoesOnFromAnother) {
  H265ParameterSets::Slice slice;
  slice.header.is_first = true;
  slice.header.type = H265SliceType::kP;
  slice.header.references = {7, 0};
  slice.header.context_table = 1;
  slice.parameters.has_reordering = true;
  H265ReferenceSet set = {.before = {{.distance = -1, .is_used = true},
                                     {.distance = -4, .is_used = true}},
                          .after = {{.distance = 2, .is_used = true},
                                    {.distance = 3, .is_used = true}}};
  slice.sequence.reference_sets = {H265ReferenceSet(), set};
  H265SlicePlace place = {.goes_on_from_last = true, .used = 5};
  ASSERT_OK_AND_ASSIGN(H265ParameterSets::Slice read,
                       Present(ReadBack(slice, place)));
  EXPECT_THAT(read.header.references[0], Eq(7U));
  EXPECT_THAT(read.header.merge_candidates, Eq(5U));
  // There may be 16.
  std::vector<H265ReferenceSet::Picture> &before =
      slice.sequence.reference_sets.back().before;
  for (uint32_t used : {16U, 17U}) {
    before.clear();
    for (int32_t i = 1; std::cmp_less(i, used - 3); ++i) {
      before.push_back({.distance = -i, .is_used = true});
    }
    before.push_back({.distance = -20, .is_used = true});
    ASSERT_THAT(before.size() + 3, Eq(used));
    place.used = used;
    EXPECT_EQ(ReadBack(slice, place).has_value(), used == 16);
  }
}

}  // namespace
}  // namespace refold
