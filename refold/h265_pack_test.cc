// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_pack.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/h264_nal.h"
#include "refold/h264_syntax.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/hash.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/h265_payloads.h"
#include "refold/testonly/h265_random_elements.h"
#include "refold/testonly/own.h"
#include "refold/testonly/test_videos.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Le;
using ::testing::Lt;
using ::testing::SizeIs;

absl::StatusOr<std::vector<uint8_t>> ReadStream(std::string_view name) {
  return ReadTestVideo(absl::StrCat("h265_", name, ".265"));
}

uint32_t TypeOf(std::span<const uint8_t> unit) {
  return ReadH265UnitHeader(unit).value_or(H265UnitHeader()).type;
}

bool IsSlice(std::span<const uint8_t> unit) { return TypeOf(unit) < 32; }

// The whole file is a test of each level.
constexpr H265Level kLevel = IS_FAST ? H265Level::kFast : H265Level::kSmall;

struct Packed {
  std::string file;
  std::string rest;
  std::string record;
  H265PackWriter::Written written;
};

// Makes a file and packs it.
class TestPacker {
 public:
  explicit TestPacker(const H265PackOptions &options, size_t length_bytes = 0)
      : length_bytes_(length_bytes),
        rest_(*OpenBytes("", testing::TempDir())),
        record_(*OpenBytes("", testing::TempDir())),
        writer_(AtLevel(options), rest_, record_) {}

  void Rest(std::string_view bytes) {
    file_ += bytes;
    EXPECT_THAT(writer_.Rest(bedrock::BlobOf(bytes)), IsOk());
  }
  // Whether it was taken as a slice.
  bool Unit(std::span<const uint8_t> unit) {
    stream_.Show(unit);
    return UnitOf(stream_, unit);
  }
  // The same of another stream.
  bool UnitOf(H265Stream &stream, std::span<const uint8_t> unit) {
    std::string length;
    for (size_t i = length_bytes_; i > 0; --i) {
      length += static_cast<char>(unit.size() >> (8 * (i - 1)));
    }
    if (ValueOrFailure(writer_.Slice(stream, unit, length_bytes_))) {
      file_ += length;
      file_.append(unit.begin(), unit.end());
      return true;
    }
    Rest(length);
    Rest(std::string(unit.begin(), unit.end()));
    return false;
  }
  void Show(std::span<const uint8_t> unit) { stream_.Show(unit); }
  bool MayGoOn(std::span<const uint8_t> begin, bool only_next) {
    return writer_.Look(stream_, begin, only_next).may_go_on;
  }

  absl::StatusOr<Packed> Finish() {
    Packed all = {.file = file_, .rest = {}, .record = {}, .written = {}};
    ASSIGN_OR_RETURN(all.written, writer_.Finish());
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> rest, BorrowFile(rest_));
    ASSIGN_OR_RETURN(all.rest, ReadAll(*rest));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> record, BorrowFile(record_));
    ASSIGN_OR_RETURN(all.record, ReadAll(*record));
    EXPECT_THAT(all.written.rest, Eq(all.rest.size()));
    EXPECT_THAT(all.written.record, Eq(all.record.size()));
    return all;
  }

 private:
  static H265PackOptions AtLevel(H265PackOptions options) {
    options.level = kLevel;
    return options;
  }

  const size_t length_bytes_;
  bedrock::FileDescriptor rest_;
  bedrock::FileDescriptor record_;
  H265PackWriter writer_;
  H265Stream stream_;
  std::string file_;
};

// Says of each block that it is skipped.
class SkippedElements : public H265RandomElements {
 public:
  using H265RandomElements::H265RandomElements;
  bool Split(const H265Place &, uint32_t, bool) { return false; }
  bool Skipped(const H265Place &, uint32_t, bool) { return true; }
};

// Appends elements for `trees` blocks of a picture, or all.
template <class Elements = H265RandomElements>
void AddElements(const H265ParameterSets::Slice &slice, std::mt19937 &random,
                 std::vector<uint8_t> &payload, size_t trees = 0) {
  H265Picture picture;
  EXPECT_TRUE(picture.Begin(slice));
  H265KeptContexts kept;
  Elements in(slice, trees == 0 ? picture.trees() : trees, /*are_wild=*/false,
              random);
  H264BitsOut bits(payload);
  H265Syntax out(bits, kept, slice.header);
  EXPECT_TRUE(H265Walk(slice, picture, in, out).Run());
}

absl::StatusOr<std::string> Rebuild(std::string_view rest,
                                    std::string_view record) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   OpenOwning(H265PackAt(kLevel), "",
                              Own(InMemory(rest), InMemory(record))));
  return ReadAll(*file);
}

// The units of a stream, with something between them.
absl::StatusOr<Packed> PackStream(std::string_view name,
                                  const H265PackOptions &options,
                                  size_t length_bytes = 0) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream, ReadStream(name));
  TestPacker packer(options, length_bytes);
  size_t count = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    if (count++ % 5 != 1) packer.Rest(count % 7 == 0 ? "some sound" : "head");
    packer.Unit(unit);
  }
  packer.Rest("end");
  return packer.Finish();
}

class H265PackTest : public ::testing::TestWithParam<std::string> {};

TEST_P(H265PackTest, TheFileComesBack) {
  for (size_t length_bytes : std::to_array<size_t>({0, 2, 3, 4})) {
    ASSERT_OK_AND_ASSIGN(
        Packed all,
        PackStream(GetParam(), {.usual_chunk = 20'000}, length_bytes));
    // It is compared with ==, as what gtest says of so long a text takes long.
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
    EXPECT_TRUE(rebuilt == all.file);
    EXPECT_THAT(all.written.slices, Ge(16U));
    EXPECT_THAT(all.rest, SizeIs(Lt(4000U)));
  }
}

INSTANTIATE_TEST_SUITE_P(Streams, H265PackTest,
                         ::testing::Values("cautious", "chroma_422",
                                           "chroma_444", "fine", "lossless",
                                           "mono", "slices", "slow", "usual",
                                           // Those that no encoder makes.
                                           "full", "plain", "tiles",
                                           "wavefronts", "wide"),
                         [](const auto &test) { return test.param; });

// A chunk that begins anywhere needs the sets that were in effect there.
TEST(H265PackTest, StreamsWithOtherSetsFollowOneAnother) {
  TestPacker packer({.usual_chunk = 5'000}, 4);
  uint64_t slices = 0;
  for (std::string_view name :
       {"usual", "tiles", "chroma_422", "usual", "mono"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream(name));
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      EXPECT_EQ(packer.Unit(unit), IsSlice(unit));
      if (IsSlice(unit)) ++slices;
    }
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.written.slices, Eq(slices));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// As two tracks of a file. Their segments may depend on others, and only a
// segment of the same stream may stand between them.
TEST(H265PackTest, StreamsMayStandAmongOneAnother) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> tiles, ReadStream("tiles"));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> usual, ReadStream("usual"));
  std::vector<std::span<const uint8_t>> one = UnitsOf(tiles);
  std::vector<std::span<const uint8_t>> other = UnitsOf(usual);
  TestPacker packer({}, 4);
  H265Stream second;
  uint64_t slices = 0;
  for (size_t i = 0; i < std::min(one.size(), other.size()); ++i) {
    if (packer.Unit(one[i])) ++slices;
    second.Show(other[i]);
    if (packer.UnitOf(second, other[i])) ++slices;
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.written.slices, Eq(slices));
  EXPECT_THAT(slices, Gt(other.size()));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// In a container the sets may stand in its header.
TEST(H265PackTest, SetsMayBeElsewhere) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  TestPacker packer({}, 4);
  TestPacker without({}, 4);
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    if (!IsSlice(unit)) {
      packer.Show(unit);
      continue;
    }
    packer.Unit(unit);
    without.Unit(unit);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.written.slices, Eq(30U));
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
  ASSERT_OK_AND_ASSIGN(Packed none, without.Finish());
  EXPECT_THAT(none.written.slices, Eq(0U));
  EXPECT_THAT(Rebuild(none.rest, none.record), IsOkAndHolds(none.file));
}

absl::StatusOr<std::vector<Chunk>> ChunksOf(const Packed &all) {
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.rest);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents_bytes.get(), *record_bytes));
  return AllChunks(*table);
}

TEST(H265PackTest, AChunkIsAsLongAsItShouldBe) {
  constexpr size_t kUsual = 5'000;
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("slices"));
  TestPacker packer({.usual_chunk = kUsual});
  size_t longest = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    longest = std::max(longest, unit.size());
    packer.Unit(unit);
  }
  packer.Rest(std::string(100'000, 'a'));
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, ChunksOf(all));
  EXPECT_THAT(chunks, SizeIs(Ge(all.file.size() / kUsual / 4)));
  EXPECT_THAT(chunks, SizeIs(Le(all.file.size() / kUsual + 1)));
  for (const Chunk &chunk : chunks) {
    EXPECT_THAT(chunk.packed_size, Le(4 * kUsual + 3 * longest));
  }
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// Pictures that say little take time too.
TEST(H265PackTest, AChunkEndsAfterSoManyPictures) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  auto count = [&](uint64_t cells) -> absl::StatusOr<size_t> {
    TestPacker packer({.usual_cells = cells});
    for (std::span<const uint8_t> unit : UnitsOf(stream)) packer.Unit(unit);
    ASSIGN_OR_RETURN(Packed all, packer.Finish());
    EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
    ASSIGN_OR_RETURN(std::vector<Chunk> chunks, ChunksOf(all));
    return chunks.size();
  };
  EXPECT_THAT(count(uint64_t{1} << 40), IsOkAndHolds(1U));
  // Each picture has some.
  EXPECT_THAT(count(1), IsOkAndHolds(30U));
}

// It ends before the slice that would make it too long is checked, so also
// before one that is then refused.
TEST(H265PackTest, AChunkEndsBeforeTheNextSliceIsChecked) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  std::vector<std::span<const uint8_t>> units = UnitsOf(stream);
  auto slice = std::ranges::find_if(units, IsSlice);
  ASSERT_TRUE(slice != units.end());
  TestPacker packer({.usual_chunk = 1'000});
  size_t size = 0;
  for (auto unit = units.begin(); unit <= slice; ++unit) {
    EXPECT_EQ(packer.Unit(*unit), unit == slice);
    size += unit->size();
  }
  EXPECT_THAT(size, Gt(1'000U));
  EXPECT_FALSE(packer.Unit(slice->first(slice->size() * 2 / 3)));
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, ChunksOf(all));
  ASSERT_THAT(chunks, SizeIs(2U));
  EXPECT_THAT(chunks.front().packed_size, Eq(size));
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// After a slice that was refused, the tiles of its picture are others.
TEST(H265PackTest, TilesMayChangeInsideAPicture) {
  std::mt19937 random(1);
  for (int round = 0; round < 20; ++round) {
    H265ParameterSets::Slice slice;
    slice.sequence.width = 64;
    slice.sequence.height = 64;
    slice.header.is_first = true;
    TestPacker packer({});
    packer.Unit(
        H265Unit(kH265SequenceSet, H265SequencePayload(slice.sequence)));
    packer.Unit(
        H265Unit(kH265PictureSet, H265ParametersPayload(slice.parameters)));
    H265SlicePlace place = {.unit_type = 20};
    std::vector<uint8_t> payload = H265SliceBeginningOf(slice, place);
    AddElements(slice, random, payload, 2);
    EXPECT_TRUE(packer.Unit(H265Unit(20, payload)));

    slice.header.is_first = false;
    slice.header.address = 2;
    payload = H265SliceBeginningOf(slice, place);
    for (int i = 0; i < 50; ++i) {
      payload.push_back(static_cast<uint8_t>(random()));
    }
    EXPECT_FALSE(packer.Unit(H265Unit(20, payload)));

    slice.parameters.has_tiles = true;
    slice.parameters.tile_columns = 2;
    packer.Unit(
        H265Unit(kH265PictureSet, H265ParametersPayload(slice.parameters)));
    slice.header.address = 9;
    payload = H265SliceBeginningOf(slice, place);
    AddElements(slice, random, payload, 5);
    EXPECT_TRUE(packer.Unit(H265Unit(20, payload)));
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
  }
}

// No read may have to make a whole file, even if no picture ever begins.
TEST(H265PackTest, AChunkEndsAlsoWithoutAPicture) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("slices"));
  TestPacker packer({.usual_chunk = 5'000});
  // That each slice takes too long shows only when it was read.
  TestPacker slow({.usual_cells = 1});
  size_t slices = 0;
  size_t longest = 0;
  for (int i = 0; i < 3; ++i) {
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      packer.Show(unit);
      slow.Show(unit);
      // The first bit after the header is set if it is the first of a picture.
      if (!IsSlice(unit) || unit[2] >= 0x80) continue;
      EXPECT_TRUE(packer.Unit(unit));
      EXPECT_TRUE(slow.Unit(unit));
      ++slices;
      longest = std::max(longest, unit.size());
    }
  }
  ASSERT_OK_AND_ASSIGN(Packed each, slow.Finish());
  EXPECT_THAT(ChunksOf(each), IsOkAndHolds(SizeIs(slices)));
  EXPECT_THAT(Rebuild(each.rest, each.record), IsOkAndHolds(each.file));
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, ChunksOf(all));
  EXPECT_THAT(chunks, SizeIs(Ge(2U)));
  for (const Chunk &chunk : chunks) {
    EXPECT_THAT(chunk.packed_size, Lt(20'000 + longest));
  }
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

std::vector<uint8_t> WithHeader(std::span<const uint8_t> unit,
                                const std::vector<uint8_t> &payload) {
  std::vector<uint8_t> bytes = EscapeNal(payload);
  bytes.insert(bytes.begin(), unit.begin(), unit.begin() + 2);
  return bytes;
}

TEST(H265PackTest, ZerosAfterASliceAndUnitsThatAreNone) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  TestPacker packer({}, 3);
  size_t count = 0;
  size_t slices = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(2)).value_or(std::vector<uint8_t>());
    size_t size = payload.size();
    payload.resize(size + count % 9);
    std::vector<uint8_t> longer = WithHeader(unit, payload);
    if (packer.Unit(longer)) ++slices;
    // Cut, and with bytes that would be the start of another.
    EXPECT_FALSE(packer.Unit(unit.first(count % unit.size())));
    longer.insert(longer.end(), {0, 0, 1});
    EXPECT_FALSE(packer.Unit(longer));
    // With other bytes, or with too many zeros.
    payload.resize(size);
    payload.push_back(1);
    EXPECT_FALSE(packer.Unit(WithHeader(unit, payload)));
    payload.back() = 0;
    payload.resize(size + 5'000);
    EXPECT_FALSE(packer.Unit(WithHeader(unit, payload)));
    ++count;
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(slices, Eq(30U));
  EXPECT_THAT(all.written.slices, Eq(30U));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// A slice that turns out to be none leaves no trace in the chunk, wherever that
// shows: the record is as if it had been known before. (Only slices that depend
// on another tell: none is taken after one that was refused; and a chunk may
// end before a slice that is then refused, so here all are in one.)
TEST(H265PackTest, ARefusedSliceLeavesNoTrace) {
  for (std::string_view name : {"slices", "usual"}) {
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream(name));
    std::vector<std::span<const uint8_t>> units = UnitsOf(stream);
    std::mt19937 random(1);
    for (size_t round = 0; round < 12; ++round) {
      TestPacker packer({}, 4);
      TestPacker knows({}, 4);
      size_t refused = 0;
      for (std::span<const uint8_t> unit : units) {
        if (IsSlice(unit) && random() % 4 == 0) {
          std::vector<uint8_t> payload =
              UnescapeNal(unit.subspan(2)).value_or(std::vector<uint8_t>());
          // Its last bits, its data anywhere, or what follows it.
          size_t at = payload.size() - 1;
          if (round % 3 == 0) at -= random() % (payload.size() / 2);
          payload[at] ^= static_cast<uint8_t>(1U << random() % 8);
          if (round % 3 == 2) payload.push_back(1);
          std::vector<uint8_t> other = WithHeader(unit, payload);
          if (packer.Unit(other)) {
            knows.Unit(other);
          } else {
            ++refused;
            std::string length;
            for (size_t i = 4; i > 0; --i) {
              length += static_cast<char>(other.size() >> (8 * (i - 1)));
            }
            knows.Rest(length);
            knows.Rest(std::string(other.begin(), other.end()));
          }
        }
        EXPECT_EQ(packer.Unit(unit), knows.Unit(unit));
      }
      EXPECT_THAT(refused, Gt(0U));
      ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
      ASSERT_OK_AND_ASSIGN(Packed same, knows.Finish());
      EXPECT_TRUE(all.record == same.record) << name << " " << round;
      EXPECT_TRUE(all.rest == same.rest);
      ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
      EXPECT_TRUE(rebuilt == all.file);
    }
  }
}

// The same after many slices: only so many are kept to be written again.
TEST(H265PackTest, ARefusedSliceAfterManyLeavesNoTrace) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.sequence.width = 64;
  slice.sequence.height = 64;
  slice.header.is_first = true;
  std::vector<uint8_t> payload = H265SliceBeginningOf(slice, {.unit_type = 20});
  AddElements(slice, random, payload);
  std::vector<uint8_t> unit = H265Unit(20, payload);
  payload.push_back(1);
  std::vector<uint8_t> other = H265Unit(20, payload);
  for (int count : {300, 1'100}) {
    TestPacker packer({});
    TestPacker knows({});
    for (TestPacker *one : {&packer, &knows}) {
      one->Unit(
          H265Unit(kH265SequenceSet, H265SequencePayload(slice.sequence)));
      one->Unit(
          H265Unit(kH265PictureSet, H265ParametersPayload(slice.parameters)));
      for (int i = 0; i < count; ++i) EXPECT_TRUE(one->Unit(unit));
    }
    EXPECT_FALSE(packer.Unit(other));
    knows.Rest(std::string(other.begin(), other.end()));
    EXPECT_TRUE(packer.Unit(unit));
    EXPECT_TRUE(knows.Unit(unit));
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(Packed same, knows.Finish());
    EXPECT_TRUE(all.record == same.record);
    EXPECT_THAT(all.written.slices, Eq(static_cast<uint64_t>(count) + 1));
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
    EXPECT_TRUE(rebuilt == all.file);
  }
}

// A header may say sizes of the parts of its data that they do not have.
TEST(H265PackTest, KeepsWrongSizesOfParts) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  H265ParameterSets sets;
  TestPacker packer({});
  size_t changed = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(2)).value_or(std::vector<uint8_t>());
    sets.Read(TypeOf(unit), payload);
    std::optional<H265ParameterSets::Slice> slice =
        sets.ReadSlice({.type = TypeOf(unit)}, payload, {});
    if (slice.has_value() && slice->header.part_sizes > 0) {
      size_t bit =
          slice->header.part_sizes_at + slice->header.part_size_bits - 1;
      payload[bit / 8] ^= static_cast<uint8_t>(0x80U >> bit % 8);
      ++changed;
    }
    EXPECT_EQ(packer.Unit(WithHeader(unit, payload)), IsSlice(unit));
  }
  EXPECT_THAT(changed, Gt(10U));
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.written.slices, Eq(30U));
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// Read with the wrong sets, a slice may seem to end before its data does.
TEST(H265PackTest, SlicesWithTheSetsOfOthersStayAsTheyAre) {
  constexpr std::array<std::string_view, 5> kNames = {"usual", "slow", "fine",
                                                      "slices", "tiles"};
  for (std::string_view sets : kNames) {
    for (std::string_view name : kNames) {
      ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> other, ReadStream(sets));
      ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream(name));
      TestPacker packer({}, 4);
      for (std::span<const uint8_t> unit : UnitsOf(other)) packer.Show(unit);
      for (std::span<const uint8_t> unit : UnitsOf(stream)) {
        if (IsSlice(unit)) packer.Unit(unit);
      }
      ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
      ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
      EXPECT_TRUE(rebuilt == all.file) << name << " with the sets of " << sets;
    }
  }
}

TEST(H265PackTest, AReadNeedsOnlyItsChunk) {
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("fine", {.usual_chunk = 30'000}));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> file,
      OpenOwning(H265PackAt(kLevel), "",
                 Own(InMemory(all.rest), InMemory(all.record))));
  std::mt19937 random(1);
  for (int i = 0; i < 20; ++i) {
    size_t offset = random() % (all.file.size() - 100);
    EXPECT_THAT(ReadText(*file, offset, 100),
                IsOkAndHolds(all.file.substr(offset, 100)));
  }
}

// `all`, which has one chunk, after `change` made another table of it.
absl::StatusOr<std::string> RebuildChanged(
    const Packed &all,
    absl::FunctionRef<void(Chunk &chunk, std::string &sets)> change) {
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.rest);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents_bytes.get(), *record_bytes));
  EXPECT_EQ(table->count(), 1);
  ASSIGN_OR_RETURN(Chunk chunk, table->ChunkAt(0));
  std::string sets(table->file_record());
  ASSIGN_OR_RETURN(std::string record, table->RecordOf(chunk));
  change(chunk, sets);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(out);
  RETURN_IF_ERROR(writer.Add(
      chunk.contents_offset, chunk.contents_size,
      bedrock::BlobOf(std::string_view(all.file).substr(0, chunk.packed_size)),
      record));
  RETURN_IF_ERROR(writer.Finish(sets).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> changed, BorrowFile(out));
  ASSIGN_OR_RETURN(std::string bytes, ReadAll(*changed));
  return Rebuild(std::string_view(all.rest).substr(0, chunk.contents_size),
                 bytes);
}

// It is seen at once, and not when the bytes are compared.
auto IsDamaged() {
  return StatusIs(absl::StatusCode::kDataLoss, HasSubstr("damaged record"));
}

// A table that is sound itself may still ask for what cannot be.
TEST(H265PackTest, RefusesWhatDoesNotAddUp) {
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("usual", {}));
  ASSERT_OK_AND_ASSIGN(std::string same,
                       RebuildChanged(all, [](Chunk &, std::string &) {}));
  EXPECT_TRUE(same == all.file);
  // The rest ends before a slice.
  EXPECT_THAT(RebuildChanged(
                  all, [](Chunk &chunk, auto &) { chunk.contents_size = 20; }),
              IsDamaged());
  // The slices are longer than the chunk.
  EXPECT_THAT(RebuildChanged(
                  all, [](Chunk &chunk, auto &) { chunk.packed_size = 900; }),
              IsDamaged());
  for (const std::string &sets :
       {std::string(), std::string("\x20\1a", 3), std::string("\x21\5a", 3),
        absl::StrCat("\x21", "\x81\x20", std::string(4097, 'a'))}) {
    EXPECT_THAT(
        RebuildChanged(
            all, [&](Chunk &, std::string &all_sets) { all_sets = sets; }),
        IsDamaged());
  }
  EXPECT_THAT(OpenOwning(H265PackAt(kLevel), "a",
                         Own(InMemory(all.rest), InMemory(all.record))),
              IsDamaged());
  EXPECT_THAT(OpenOwning(H265PackAt(kLevel), "", Own(InMemory(all.rest))),
              IsDamaged());
}

// So that no read takes longer than one of the largest chunk that is written.
TEST(H265PackTest, ReadsNoChunkThatIsTooLarge) {
  constexpr size_t kMost = H265PackWriter::kMostChunk;
  std::string bytes(kMost + 1, 'a');
  for (size_t size : {kMost, kMost + 1}) {
    for (size_t record_size : {size_t{0}, 2 * kMost, 2 * kMost + 1}) {
      ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                           OpenBytes("", testing::TempDir()));
      ChunkTableWriter writer(file);
      // It is none that can be read, but that is seen only later.
      std::string record(record_size, 'a');
      std::string_view packed = std::string_view(bytes).substr(0, size);
      ASSERT_THAT(writer.Add(0, size, bedrock::BlobOf(packed), record), IsOk());
      ASSERT_THAT(writer.Finish("").status(), IsOk());
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> table,
                           BorrowFile(file));
      ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*table));
      absl::StatusOr<std::string> rebuilt = Rebuild(packed, all);
      if (size == kMost && record_size == 0) {
        ASSERT_THAT(rebuilt, IsOk());
        EXPECT_TRUE(*rebuilt == packed);
      } else {
        EXPECT_THAT(rebuilt, IsDamaged());
      }
    }
  }
}

// Of slices of a few bytes, of which none is the first of its picture, though
// each covers nearly all of a large one.
TEST(H265PackTest, AReadHasOnlySoManyCells) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.sequence.width = 8192;
  slice.sequence.height = 4096;
  slice.sequence.tree = 6;
  slice.header.type = H265SliceType::kP;
  slice.header.address = 1;
  slice.header.merge_candidates = 1;
  slice.header.references = {1, 0};
  slice.header.context_table = 1;
  H265ReferenceSet set;
  set.before.push_back({.distance = -1, .is_used = true});
  std::vector<uint8_t> payload =
      H265SliceBeginningOf(slice, {.own_set = set, .used = 1});
  AddElements<SkippedElements>(slice, random, payload, 128 * 64 - 1);
  std::vector<uint8_t> unit = H265Unit(1, payload);
  EXPECT_THAT(unit, SizeIs(Lt(200U)));
  for (bool has_limit : {true, false}) {
    TestPacker packer(has_limit ? H265PackOptions()
                                : H265PackOptions{.usual_cells = UINT32_MAX});
    packer.Unit(
        H265Unit(kH265SequenceSet, H265SequencePayload(slice.sequence)));
    packer.Unit(
        H265Unit(kH265PictureSet, H265ParametersPayload(slice.parameters)));
    for (int i = 0; i < 40; ++i) EXPECT_TRUE(packer.Unit(unit));
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, ChunksOf(all));
    EXPECT_THAT(chunks, SizeIs(has_limit ? 2 : 1));
    // What reads a record refuses more too.
    absl::StatusOr<std::string> rebuilt = Rebuild(all.rest, all.record);
    if (has_limit) {
      EXPECT_THAT(rebuilt, IsOkAndHolds(all.file));
    } else {
      EXPECT_THAT(rebuilt, IsDamaged());
    }
  }
}

// Of these the writer makes none.
TEST(H265PackTest, WritesNoChunkThatIsTooLarge) {
  constexpr size_t kMost = H265PackWriter::kMostChunk;
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("tiles"));
  std::vector<std::span<const uint8_t>> units = UnitsOf(stream);
  auto dependent = std::ranges::find_if(units, [](const auto &unit) {
    // Not the first of a picture, and then this flag after the set's number.
    return IsSlice(unit) && (unit[2] & 0xE0) == 0x60;
  });
  ASSERT_TRUE(dependent != units.end());
  for (bool has_room : {true, false}) {
    TestPacker packer({.usual_chunk = kMost});
    size_t size = 0;
    for (auto unit = units.begin(); unit != dependent; ++unit) {
      packer.Unit(*unit);
      size += unit->size();
    }
    // Up to where the next one just fits, or does not.
    packer.Rest(std::string(
        kMost - size - dependent->size() + (has_room ? 0 : 1), 'a'));
    EXPECT_EQ(packer.Unit(*dependent), has_room);
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, ChunksOf(all));
    EXPECT_THAT(chunks.front().packed_size, Eq(kMost));
    EXPECT_THAT(chunks, SizeIs(has_room ? 1 : 2));
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
    EXPECT_TRUE(rebuilt == all.file);
  }
}

// Of a slice whose length does not fit, or that says it in more bytes than any.
TEST(H265PackTest, LengthsHaveToFit) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadStream("usual"));
  for (size_t length_bytes : {1U, 2U, 4U, 5U}) {
    TestPacker packer({}, length_bytes);
    size_t slices = 0;
    size_t expected = 0;
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      if (packer.Unit(unit)) ++slices;
      if (IsSlice(unit) && length_bytes < 5 &&
          (length_bytes > 1 || unit.size() < 256)) {
        ++expected;
      }
    }
    EXPECT_THAT(slices, Eq(expected));
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
  }
}

TEST(H265PackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::mt19937 random(1);
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("tiles", {}));
  for (int i = 0; i < 100; ++i) {
    std::string record = all.record;
    record[random() % record.size()] ^= static_cast<char>(1U << random() % 8);
    // The last bits of the coder may not matter.
    absl::StatusOr<std::string> rebuilt = Rebuild(all.rest, record);
    EXPECT_TRUE(rebuilt.ok() ? *rebuilt == all.file
                             : absl::IsDataLoss(rebuilt.status()));
    std::string rest = all.rest;
    rest[random() % rest.size()] ^= static_cast<char>(1U << random() % 8);
    EXPECT_THAT(Rebuild(rest, all.record),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

// Only slices of pictures near the last one that was taken are next to it, or
// those that begin to count again.
TEST(H265PackTest, LooksForWhatIsNext) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.sequence.order_bits = 8;
  slice.header.is_first = true;
  TestPacker packer({});
  packer.Unit(H265Unit(33, H265SequencePayload(slice.sequence)));
  packer.Unit(H265Unit(34, H265ParametersPayload(slice.parameters)));
  auto unit = [&](uint32_t type, uint32_t order) {
    H265SlicePlace place = {
        .unit_type = type, .order = order, .own_set = H265ReferenceSet()};
    std::vector<uint8_t> payload = H265SliceBeginningOf(slice, place);
    AddElements(slice, random, payload);
    return H265Unit(type, payload);
  };
  // Before any was taken each may be.
  EXPECT_TRUE(packer.MayGoOn(unit(1, 100), /*only_next=*/true));
  ASSERT_TRUE(packer.Unit(unit(1, 5)));
  for (uint32_t order : {5U, 6U, 37U}) {
    EXPECT_TRUE(packer.MayGoOn(unit(1, order), /*only_next=*/true));
  }
  EXPECT_FALSE(packer.MayGoOn(unit(1, 38), /*only_next=*/true));
  EXPECT_TRUE(packer.MayGoOn(unit(1, 38), /*only_next=*/false));
  ASSERT_TRUE(packer.Unit(unit(1, 100)));
  EXPECT_FALSE(packer.MayGoOn(unit(1, 5), /*only_next=*/true));
  EXPECT_TRUE(packer.MayGoOn(unit(20, 0), /*only_next=*/true));

  EXPECT_FALSE(packer.MayGoOn({}, false));
  // Neither a set, nor a slice with what the escapes do not leave.
  std::vector<uint8_t> other = unit(1, 5);
  other.insert(other.end(), {0, 0, 0});
  EXPECT_FALSE(packer.MayGoOn(other, false));
  EXPECT_FALSE(
      packer.MayGoOn(H265Unit(33, H265SequencePayload(slice.sequence)), false));
}

// Who reads a record needs the whole header at once, so a longer one stays in
// the rest.
TEST(H265PackTest, AHeaderMayBeTooLong) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.sequence.width = 512;
  slice.sequence.height = 512;
  slice.parameters.has_wavefronts = true;
  slice.header.is_first = true;
  slice.header.part_size_bits = 32;
  TestPacker packer({});
  packer.Unit(H265Unit(33, H265SequencePayload(slice.sequence)));
  packer.Unit(H265Unit(34, H265ParametersPayload(slice.parameters)));
  for (uint32_t parts : {200U, 300U}) {
    slice.header.part_sizes = parts;
    std::vector<uint8_t> payload =
        H265SliceBeginningOf(slice, {.unit_type = 20});
    AddElements(slice, random, payload);
    EXPECT_EQ(packer.Unit(H265Unit(20, payload)), parts == 200);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// More would take more memory than any stream is worth.
TEST(H265PackTest, ARecordHasOnlySoManySets) {
  std::mt19937 random(1);
  H265ParameterSets::Slice slice;
  slice.header.is_first = true;
  std::vector<uint8_t> sequence = H265SequencePayload(slice.sequence);
  TestPacker packer({});
  packer.Show(H265Unit(34, H265ParametersPayload(slice.parameters)));
  std::vector<uint8_t> payload = H265SliceBeginningOf(slice, {.unit_type = 20});
  AddElements(slice, random, payload);
  std::vector<uint8_t> unit = H265Unit(20, payload);
  // One place is the picture set's.
  constexpr size_t kMost = 4095;
  for (size_t i = 0; i < kMost + 5; ++i) {
    // What its profile is compatible with changes nothing.
    sequence[2] = static_cast<uint8_t>(i >> 8);
    sequence[3] = static_cast<uint8_t>(i);
    packer.Show(H265Unit(33, sequence));
    ASSERT_EQ(packer.Unit(unit), i < kMost);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

TEST(H265PackTest, StreamsHaveSetsOfTheirOwn) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> usual, ReadStream("usual"));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> slow, ReadStream("slow"));
  H265Stream one;
  H265Stream other;
  EXPECT_TRUE(one.IsLike(other));
  for (std::span<const uint8_t> unit : UnitsOf(usual)) {
    bool is_set = TypeOf(unit) == 33 || TypeOf(unit) == 34;
    EXPECT_FALSE(one.Has(unit));
    EXPECT_EQ(one.Show(unit), is_set);
    EXPECT_EQ(one.Has(unit), is_set);
  }
  EXPECT_FALSE(one.IsLike(other));
  for (std::span<const uint8_t> unit : UnitsOf(slow)) other.Show(unit);
  EXPECT_FALSE(one.IsLike(other));

  // One of another layer, and one that is too long.
  std::vector<uint8_t> set = H265Unit(33, H265SequencePayload(H265Sequence()));
  std::vector<uint8_t> of_layer = set;
  of_layer[1] |= 8;
  EXPECT_TRUE(other.Show(set));
  EXPECT_FALSE(other.Show(of_layer));
  set.resize(4096, 0x67);
  EXPECT_TRUE(other.Show(set));
  set.push_back(0x67);
  EXPECT_FALSE(other.Show(set));
}

// Records that are stored have to stay readable, also long ones, which
// function_outputs_test does not have. If this changes, the function needs
// another version.
TEST(H265PackTest, TheRecordNeverChanges) {
  ASSERT_OK_AND_ASSIGN(Packed all,
                       PackStream("usual", {.usual_chunk = 20'000}));
  Blake3 hash;
  hash.Update(bedrock::BlobOf(all.record));
  constexpr std::string_view kOfSmall =
      "0697e5614c9a5f055b89a214e7c978ac4b14270cdb3aa9abdb2b6d79bf308e23";
  constexpr std::string_view kOfFast =
      "3ea436c2bdba0a35d403d5be3f393768f0adad59650f296b30bf5f6cfa6052d5";
  EXPECT_THAT(hash.Hex(), Eq(IS_FAST ? kOfFast : kOfSmall));
}

TEST(H265PackTest, NothingComesFromNothing) {
  TestPacker packer({});
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.rest, IsEmpty());
  EXPECT_THAT(Rebuild("", all.record), IsOkAndHolds(""));
}

}  // namespace
}  // namespace refold
