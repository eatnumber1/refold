// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_pack.h"

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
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
#include "refold/exact_float.h"
#include "refold/file_bytes.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/hash.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/h264_payloads.h"
#include "refold/testonly/h264_random_elements.h"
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

struct Packed {
  std::string file;
  std::string rest;
  std::string record;
  H264PackWriter::Written written;
};

// Makes a file and packs it.
class TestPacker {
 public:
  explicit TestPacker(const H264PackOptions &options, size_t length_bytes = 0)
      : length_bytes_(length_bytes),
        rest_(*OpenBytes("", testing::TempDir())),
        record_(*OpenBytes("", testing::TempDir())),
        writer_(options, rest_, record_) {}

  void Rest(std::string_view bytes) {
    file_ += bytes;
    EXPECT_THAT(writer_.Rest(bedrock::BlobOf(bytes)), IsOk());
  }
  // Whether it was taken as a slice.
  bool Unit(std::span<const uint8_t> unit) {
    std::string length;
    for (size_t i = length_bytes_; i > 0; --i) {
      length += static_cast<char>(unit.size() >> (8 * (i - 1)));
    }
    stream_.Show(unit);
    if (ValueOrFailure(writer_.Slice(stream_, unit, length_bytes_))) {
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
    return H264PackWriter::Look(stream_, begin, only_next).may_go_on;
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
  const size_t length_bytes_;
  bedrock::FileDescriptor rest_;
  bedrock::FileDescriptor record_;
  H264PackWriter writer_;
  H264Stream stream_;
  std::string file_;
};

absl::StatusOr<std::string> Rebuild(std::string_view rest,
                                    std::string_view record,
                                    H264Level level = H264Level::kFast) {
  std::unique_ptr<const Function> function =
      level == H264Level::kFast    ? H264FastPackFunction()
      : level == H264Level::kSmall ? H264PackFunction()
                                   : H264DeepPackFunction();
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> file,
      OpenOwning(*function, "", Own(InMemory(rest), InMemory(record))));
  return ReadAll(*file);
}

// The units of a stream, with something between them.
absl::StatusOr<Packed> PackStream(std::string_view name,
                                  const H264PackOptions &options,
                                  size_t length_bytes = 0) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> stream, ReadTestVideo(name));
  TestPacker packer(options, length_bytes);
  size_t count = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    if (count++ % 5 != 1) packer.Rest(count % 7 == 0 ? "some sound" : "head");
    packer.Unit(unit);
  }
  packer.Rest("end");
  return packer.Finish();
}

class H264PackTest : public ::testing::TestWithParam<std::string> {};

TEST_P(H264PackTest, TheFileComesBack) {
  for (size_t length_bytes : std::to_array<size_t>({0, 2, 3, 4})) {
    ASSERT_OK_AND_ASSIGN(
        Packed all,
        PackStream(GetParam(), {.usual_chunk = 20'000}, length_bytes));
    // It is compared with ==, as what gtest says of so long a text takes long.
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
    EXPECT_TRUE(rebuilt == all.file);
    EXPECT_THAT(all.written.slices, Ge(30U));
    EXPECT_THAT(all.rest.size() + all.record.size(), Lt(all.file.size()));
  }
}

INSTANTIATE_TEST_SUITE_P(Streams, H264PackTest,
                         ::testing::Values("high", "intra", "main", "slices",
                                           "temporal", "ten_bits", "chroma_422",
                                           "mono", "cavlc"),
                         [](const auto &test) { return test.param; });

// A level that takes more work, and the one before it.
struct Levels {
  std::string_view name;
  H264Level level;
  H264Level before;
};

class H264PackLevelTest
    : public ::testing::TestWithParam<std::tuple<Levels, std::string>> {};

TEST_P(H264PackLevelTest, TheFileComesBackFromLess) {
  const auto &[levels, name] = GetParam();
  ASSERT_OK_AND_ASSIGN(
      Packed all,
      PackStream(name, {.usual_chunk = 40'000, .level = levels.level}, 4));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt,
                       Rebuild(all.rest, all.record, levels.level));
  EXPECT_TRUE(rebuilt == all.file);
  EXPECT_THAT(all.written.slices, Ge(30U));
  ASSERT_OK_AND_ASSIGN(
      Packed before,
      PackStream(name, {.usual_chunk = 40'000, .level = levels.before}, 4));
  EXPECT_THAT(all.rest, Eq(before.rest));
  EXPECT_THAT(all.record.size(), Lt(before.record.size()));
}

INSTANTIATE_TEST_SUITE_P(
    Streams, H264PackLevelTest,
    ::testing::Combine(
        ::testing::Values(Levels{.name = "small",
                                 .level = H264Level::kSmall,
                                 .before = H264Level::kFast},
                          Levels{.name = "deep",
                                 .level = H264Level::kDeep,
                                 .before = H264Level::kSmall}),
        ::testing::Values("high", "intra", "main", "slices", "temporal",
                          "ten_bits", "chroma_422", "mono", "cavlc")),
    [](const auto &test) {
      return absl::StrCat(std::get<0>(test.param).name, "_",
                          std::get<1>(test.param));
    });

// A thread that rounds in another way writes nothing else, and reads with
// integers what then comes out wrong.
TEST(H264DeepPackRecordTest, DoesWithoutExactFloats) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("main"));
  auto pack = [&] {
    TestPacker packer({.level = H264Level::kDeep});
    int slices = 0;
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      if (packer.Unit(unit) && ++slices == 4) break;
    }
    return packer.Finish();
  };
  ASSERT_TRUE(HasExactFloats());
  ASSERT_OK_AND_ASSIGN(Packed all, pack());
  int before = std::fegetround();
  ASSERT_EQ(std::fesetround(FE_UPWARD), 0);
  bool has_exact = HasExactFloats();
  absl::StatusOr<Packed> again = pack();
  absl::StatusOr<std::string> rebuilt =
      Rebuild(all.rest, all.record, H264Level::kDeep);
  std::fesetround(before);
  EXPECT_FALSE(has_exact);
  ASSERT_THAT(again, IsOk());
  EXPECT_TRUE(again->record == all.record);
  EXPECT_THAT(rebuilt, IsOkAndHolds(all.file));
}

// What the walk does not know stays as it is.
TEST(H264PackTest, OtherSlicesAreInTheRest) {
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("field_pairs", {}, 4));
  EXPECT_THAT(all.written.slices, Eq(0U));
  EXPECT_TRUE(all.rest == all.file);
  EXPECT_THAT(all.record.size(), Lt(1000U));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// A chunk that begins anywhere needs the sets that were in effect there.
TEST(H264PackTest, StreamsWithOtherSetsFollowOneAnother) {
  TestPacker packer({.usual_chunk = 5'000}, 4);
  std::vector<std::vector<uint8_t>> streams;
  for (std::string_view name :
       {"high", "main", "cavlc", "ten_bits", "high", "mono"}) {
    ASSERT_OK_AND_ASSIGN(streams.emplace_back(), ReadTestVideo(name));
  }
  for (const std::vector<uint8_t> &stream : streams) {
    for (std::span<const uint8_t> unit : UnitsOf(stream)) packer.Unit(unit);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.written.slices, Eq(180U));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// In a container the sets may stand in its header.
TEST(H264PackTest, SetsMayBeElsewhere) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  TestPacker packer({}, 4);
  TestPacker without({}, 4);
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    uint32_t type = unit[0] & 31U;
    if (type == 7 || type == 8) {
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

TEST(H264PackTest, AChunkIsAsLongAsItShouldBe) {
  constexpr size_t kUsual = 5'000;
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("slices"));
  TestPacker packer({.usual_chunk = kUsual});
  size_t longest = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    longest = std::max(longest, unit.size());
    packer.Unit(unit);
  }
  packer.Rest(std::string(100'000, 'a'));
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.rest);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, AllChunks(*table));
  EXPECT_THAT(chunks, SizeIs(Ge(all.file.size() / kUsual / 4)));
  EXPECT_THAT(chunks, SizeIs(Le(all.file.size() / kUsual + 1)));
  for (const Chunk &chunk : chunks) {
    EXPECT_THAT(chunk.packed_size, Le(4 * kUsual + 4 * longest));
  }
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

TEST(H264PackTest, ZerosAfterASliceAndUnitsThatAreNone) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("high"));
  TestPacker packer({}, 3);
  size_t count = 0;
  size_t slices = 0;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
    payload.resize(payload.size() + count % 9);
    std::vector<uint8_t> longer = EscapeNal(payload);
    longer.insert(longer.begin(), unit[0]);
    if (packer.Unit(longer)) ++slices;
    // Cut, and with bytes that would be the start of another.
    EXPECT_FALSE(packer.Unit(unit.first(count % unit.size())));
    longer.insert(longer.end(), {0, 0, 1});
    EXPECT_FALSE(packer.Unit(longer));
    ++count;
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(slices, Eq(30U));
  EXPECT_THAT(all.written.slices, Eq(30U));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
  EXPECT_TRUE(rebuilt == all.file);
}

// Read with the wrong sets, a slice may seem to end before its data does.
TEST(H264PackTest, SlicesWithTheSetsOfOthersStayAsTheyAre) {
  constexpr std::array<std::string_view, 5> kNames = {
      "high", "intra", "temporal", "fine", "slices"};
  for (std::string_view sets : kNames) {
    for (std::string_view name : kNames) {
      ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> other, ReadTestVideo(sets));
      ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo(name));
      TestPacker packer({}, 4);
      for (std::span<const uint8_t> unit : UnitsOf(other)) packer.Show(unit);
      for (std::span<const uint8_t> unit : UnitsOf(stream)) {
        uint32_t type = unit[0] & 31U;
        if (type != 7 && type != 8) packer.Unit(unit);
      }
      ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
      ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
      EXPECT_TRUE(rebuilt == all.file) << name << " with the sets of " << sets;
    }
  }
}

TEST(H264PackTest, AReadNeedsOnlyItsChunk) {
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("fine", {.usual_chunk = 30'000}));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> file,
      OpenOwning(H264FastPackFunction(), "",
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
    absl::FunctionRef<void(Chunk &chunk, std::string &sets)> change,
    H264Level level = H264Level::kFast) {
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
                 bytes, level);
}

// A table that is sound itself may still ask for what cannot be.
TEST(H264PackTest, RefusesWhatDoesNotAddUp) {
  ASSERT_OK_AND_ASSIGN(Packed all, PackStream("main", {}));
  ASSERT_OK_AND_ASSIGN(std::string same,
                       RebuildChanged(all, [](Chunk &, std::string &) {}));
  EXPECT_TRUE(same == all.file);
  // It is seen at once, and not when the bytes are compared.
  const auto kDamaged =
      StatusIs(absl::StatusCode::kDataLoss, HasSubstr("damaged record"));
  // The rest ends before a slice.
  EXPECT_THAT(RebuildChanged(
                  all, [](Chunk &chunk, auto &) { chunk.contents_size = 20; }),
              kDamaged);
  // The slices are longer than the chunk.
  EXPECT_THAT(RebuildChanged(
                  all, [](Chunk &chunk, auto &) { chunk.packed_size = 900; }),
              kDamaged);
  for (const std::string &sets :
       {std::string(), std::string("\6\1a", 3), std::string("\7\5a", 3),
        absl::StrCat("\7", "\x81\x20", std::string(4097, 'a'))}) {
    EXPECT_THAT(
        RebuildChanged(
            all, [&](Chunk &, std::string &all_sets) { all_sets = sets; }),
        kDamaged);
  }
}

// No read may have to make a whole file, even if no picture ever begins.
TEST(H264PackTest, AChunkEndsAlsoWithoutAPicture) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("slices"));
  TestPacker packer({.usual_chunk = 5'000});
  size_t longest = 0;
  for (int i = 0; i < 3; ++i) {
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      packer.Show(unit);
      uint32_t type = unit[0] & 31U;
      // Its first bit is set if it begins with macroblock 0.
      if ((type != 1 && type != 5) || unit[1] >= 0x80) continue;
      EXPECT_TRUE(packer.Unit(unit));
      longest = std::max(longest, unit.size());
    }
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.rest);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, AllChunks(*table));
  EXPECT_THAT(chunks.size(), Ge(2U));
  for (const Chunk &chunk : chunks) {
    EXPECT_THAT(chunk.packed_size, Lt(20'000 + longest));
  }
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// A picture may be a few bytes long and takes time all the same.
TEST(H264PackTest, AChunkHasOnlySoManyMacroblocks) {
  constexpr uint64_t kMost = 1'000;
  for (H264Level level : {H264Level::kFast, H264Level::kSmall}) {
    ASSERT_OK_AND_ASSIGN(
        Packed all,
        PackStream("main", {.level = level, .most_macroblocks = kMost}));
    std::unique_ptr<const Bytes> contents = InMemory(all.rest);
    std::unique_ptr<const Bytes> record = InMemory(all.record);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                         ChunkTable::Open(contents.get(), *record));
    EXPECT_THAT(table->count(), Ge(3U));
    EXPECT_THAT(Rebuild(all.rest, all.record, level), IsOkAndHolds(all.file));

    // One reads just what the other writes, and no more.
    auto rebuild = [&](const Packed &packed) -> absl::StatusOr<std::string> {
      ASSIGN_OR_RETURN(
          std::unique_ptr<const Bytes> file,
          OpenOwning(H264PackWithLimit(level, kMost), "",
                     Own(InMemory(packed.rest), InMemory(packed.record))));
      return ReadAll(*file);
    };
    EXPECT_THAT(rebuild(all), IsOkAndHolds(all.file));
    ASSERT_OK_AND_ASSIGN(Packed longer, PackStream("main", {.level = level}));
    EXPECT_THAT(rebuild(longer), StatusIs(absl::StatusCode::kDataLoss,
                                          HasSubstr("damaged record")));
  }
}

TEST(H264PackTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::mt19937 random(1);
  // It takes long, so only a few of the deep archive.
  ASSERT_OK_AND_ASSIGN(Packed deep,
                       PackStream("main", {.level = H264Level::kDeep}));
  for (int i = 0; i < 4; ++i) {
    std::string record = deep.record;
    record[random() % record.size()] ^= static_cast<char>(1U << random() % 8);
    absl::StatusOr<std::string> rebuilt =
        Rebuild(deep.rest, record, H264Level::kDeep);
    EXPECT_TRUE(rebuilt.ok() ? *rebuilt == deep.file
                             : absl::IsDataLoss(rebuilt.status()));
  }
  for (H264Level level : {H264Level::kFast, H264Level::kSmall}) {
    ASSERT_OK_AND_ASSIGN(Packed all, PackStream("main", {.level = level}));
    for (int i = 0; i < 100; ++i) {
      std::string record = all.record;
      record[random() % record.size()] ^= static_cast<char>(1U << random() % 8);
      // The last bits of the coder may not matter.
      absl::StatusOr<std::string> rebuilt = Rebuild(all.rest, record, level);
      EXPECT_TRUE(rebuilt.ok() ? *rebuilt == all.file
                               : absl::IsDataLoss(rebuilt.status()));
      std::string rest = all.rest;
      rest[random() % rest.size()] ^= static_cast<char>(1U << random() % 8);
      EXPECT_THAT(Rebuild(rest, all.record, level),
                  StatusIs(absl::StatusCode::kDataLoss));
    }
  }
}

// Only slices of the last frame that was taken and of the next one are next to
// it, or those that begin to count again.
TEST(H264PackTest, LooksForWhatIsNext) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream, ReadTestVideo("main"));
  TestPacker packer({});
  std::vector<std::span<const uint8_t>> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    packer.Show(unit);
    uint32_t type = unit[0] & 31U;
    if (type == 1 || type == 5) slices.push_back(unit);
  }
  auto begin = [](std::span<const uint8_t> unit) {
    return unit.first(std::min(unit.size(), H264PackWriter::kMostHeader));
  };
  ASSERT_TRUE(packer.Unit(slices[0]));
  size_t far = 0;
  for (std::span<const uint8_t> slice : slices) {
    EXPECT_TRUE(packer.MayGoOn(begin(slice), /*only_next=*/false));
    if (!packer.MayGoOn(begin(slice), /*only_next=*/true)) ++far;
  }
  EXPECT_THAT(far, Ge(5U));
  for (std::span<const uint8_t> slice : slices) {
    EXPECT_TRUE(packer.MayGoOn(begin(slice), /*only_next=*/true));
    EXPECT_TRUE(packer.Unit(slice));
  }
  EXPECT_FALSE(packer.MayGoOn({}, false));
  // Neither a set, nor a slice with what the escapes do not leave.
  std::vector<uint8_t> other(slices[0].begin(), slices[0].begin() + 100);
  std::ranges::fill(std::span(other).subspan(50, 3), uint8_t{0});
  EXPECT_FALSE(packer.MayGoOn(other, false));
  other[0] = 0x67;
  EXPECT_FALSE(packer.MayGoOn(other, false));
}

std::vector<uint8_t> Unit(uint8_t first, std::span<const uint8_t> payload) {
  std::vector<uint8_t> bytes = EscapeNal(payload);
  bytes.insert(bytes.begin(), first);
  return bytes;
}

// A slice of one macroblock behind `header`.
std::vector<uint8_t> SmallSlice(const H264ParameterSets::Slice &slice,
                                std::vector<uint8_t> header,
                                std::mt19937 &random) {
  H264RandomElements in(slice, 1, /*are_wild=*/false, random);
  H264BitsOut bits(header);
  H264Syntax out(bits, slice.header);
  EXPECT_TRUE(H264Walk(slice, in, out).Run());
  return Unit(0x21, header);
}

// The length of a unit, in 4 bytes, and the unit.
std::string WithLength(std::span<const uint8_t> unit) {
  std::string all;
  for (size_t i = 4; i > 0; --i) {
    all += static_cast<char>(unit.size() >> (8 * (i - 1)));
  }
  all.append(unit.begin(), unit.end());
  return all;
}

// A slice that turns out to be none leaves no trace in the chunk, wherever that
// shows: the record is as if it had been known before. (A chunk may end before
// a slice that is then refused, so here all are in one.) A test, as whether two
// records of a whole stream are the same is far more than the solver takes.
TEST(H264PackTest, ARefusedSliceLeavesNoTrace) {
  std::mt19937 random(1);
  size_t refused = 0;
  for (int round = 0; round < 12; ++round) {
    SCOPED_TRACE(round);
    H264Level level = round % 4 == 3 ? H264Level::kSmall : H264Level::kFast;
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                         ReadTestVideo(round % 2 == 0   ? "slices"
                                       : round % 3 == 0 ? "cavlc"
                                                        : "main"));
    TestPacker packer({.level = level}, 4);
    TestPacker knows({.level = level}, 4);
    for (std::span<const uint8_t> unit : UnitsOf(stream)) {
      uint32_t type = unit[0] & 31U;
      if ((type == 1 || type == 5) && random() % 4 == 0) {
        std::vector<uint8_t> payload =
            UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
        // Its last bits, its data anywhere, or what follows it.
        size_t at = payload.size() - 1;
        if (round % 3 == 0) at -= random() % (payload.size() / 2);
        payload[at] ^= static_cast<uint8_t>(1U << random() % 8);
        if (round % 3 == 2) payload.push_back(1);
        std::vector<uint8_t> other = Unit(unit[0], payload);
        if (packer.Unit(other)) {
          EXPECT_TRUE(knows.Unit(other));
        } else {
          ++refused;
          knows.Rest(WithLength(other));
        }
      }
      EXPECT_EQ(packer.Unit(unit), knows.Unit(unit));
    }
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(Packed same, knows.Finish());
    EXPECT_TRUE(all.record == same.record);
    EXPECT_TRUE(all.rest == same.rest);
    ASSERT_OK_AND_ASSIGN(std::string rebuilt,
                         Rebuild(all.rest, all.record, level));
    EXPECT_TRUE(rebuilt == all.file);
  }
  EXPECT_THAT(refused, Gt(12U));
}

// The same after many slices: only so many are kept to be written again.
TEST(H264PackTest, ARefusedSliceAfterManyLeavesNoTrace) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  std::vector<uint8_t> unit =
      SmallSlice(slice, SliceHeader(slice, {}).Aligned(), random);
  std::vector<uint8_t> other = unit;
  other.push_back(1);
  for (uint64_t count : {300U, 1'100U}) {
    TestPacker packer({}, 4);
    TestPacker knows({}, 4);
    for (TestPacker *one : {&packer, &knows}) {
      one->Unit(Unit(0x67, SequencePayload(slice.sequence)));
      one->Unit(Unit(0x68, ParametersPayload(slice.parameters)));
      for (uint64_t i = 0; i < count; ++i) EXPECT_TRUE(one->Unit(unit));
    }
    EXPECT_FALSE(packer.Unit(other));
    knows.Rest(WithLength(other));
    EXPECT_TRUE(packer.Unit(unit));
    EXPECT_TRUE(knows.Unit(unit));
    ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(Packed same, knows.Finish());
    EXPECT_TRUE(all.record == same.record);
    EXPECT_THAT(all.written.slices, Eq(count + 1));
    EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
  }
}

// A full chunk ends before a unit that then turns out to be no slice. The file
// comes back as well if that is at the end of the chunk, but the same file is
// to have the same record on every machine.
TEST(H264PackTest, ARefusedSliceBeginsAChunk) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  std::vector<uint8_t> unit =
      SmallSlice(slice, SliceHeader(slice, {}).Aligned(), random);
  std::vector<uint8_t> other = unit;
  other.push_back(1);
  std::array<Packed, 2> packed;
  for (bool looks_like_one : {false, true}) {
    TestPacker packer({.usual_chunk = unit.size()}, 4);
    packer.Show(Unit(0x67, SequencePayload(slice.sequence)));
    packer.Show(Unit(0x68, ParametersPayload(slice.parameters)));
    EXPECT_TRUE(packer.Unit(unit));
    if (looks_like_one) {
      EXPECT_FALSE(packer.Unit(other));
    } else {
      packer.Rest(WithLength(other));
    }
    EXPECT_TRUE(packer.Unit(unit));
    Packed &all = packed[looks_like_one ? 1 : 0];
    ASSERT_OK_AND_ASSIGN(all, packer.Finish());
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(all.rest, all.record));
    EXPECT_TRUE(rebuilt == all.file);
  }
  EXPECT_TRUE(packed[0].file == packed[1].file);
  // It is in the first chunk only if nothing shows that it may be a slice.
  EXPECT_FALSE(packed[0].record == packed[1].record);
}

// Who reads a record needs the whole header at once, so a longer one stays in
// the rest.
TEST(H264PackTest, AHeaderMayBeTooLong) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  slice.header.type = H264SliceType::kP;
  slice.header.references = {1, 0};
  slice.header.context_table = 1;
  TestPacker packer({});
  packer.Unit(Unit(0x67, SequencePayload(slice.sequence)));
  packer.Unit(Unit(0x68, ParametersPayload(slice.parameters)));
  for (int commands : {10, 2000}) {
    H264PayloadBits header;
    header.Unsigned(0).Unsigned(0).Unsigned(0);
    header.Bits(0, slice.sequence.frame_number_bits);
    header.Bits(0, slice.sequence.order_bits);
    header.Bit(false).Bit(true);
    // Each puts another picture first (7.3.3.1).
    for (int i = 0; i < commands; ++i) header.Unsigned(0).Unsigned(3);
    header.Unsigned(3).Bit(false).Unsigned(0).Signed(0);
    EXPECT_EQ(packer.Unit(SmallSlice(slice, header.Aligned(), random)),
              commands == 10);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// The model for the deep archive would make pictures of what it does not know.
TEST(H264DeepPackRecordTest, RefusesWhatNobodyWrites) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  auto text = [&] {
    std::vector<uint8_t> payload = SequencePayload(slice.sequence);
    return std::string(payload.begin(), payload.end());
  };
  std::string known = text();
  slice.sequence.may_skip_transform = true;
  std::string unknown = text();
  slice.sequence.may_skip_transform = false;
  std::vector<uint8_t> unit =
      SmallSlice(slice, SliceHeader(slice, {}).Aligned(), random);
  auto pack = [&](uint32_t table_bits) {
    TestPacker packer({.level = H264Level::kDeep, .table_bits = table_bits});
    packer.Unit(Unit(0x67, SequencePayload(slice.sequence)));
    packer.Unit(Unit(0x68, ParametersPayload(slice.parameters)));
    EXPECT_TRUE(packer.Unit(unit));
    return packer.Finish();
  };
  ASSERT_OK_AND_ASSIGN(Packed all, pack(16));
  auto rebuild_with = [&](const std::string &set) {
    return RebuildChanged(
        all,
        [&](Chunk &, std::string &sets) {
          size_t place = sets.find(known);
          ASSERT_NE(place, std::string::npos);
          sets.replace(place, known.size(), set);
        },
        H264Level::kDeep);
  };
  ASSERT_EQ(unknown.size(), known.size());
  EXPECT_THAT(rebuild_with(known), IsOkAndHolds(all.file));
  EXPECT_THAT(rebuild_with(unknown), StatusIs(absl::StatusCode::kDataLoss,
                                              HasSubstr("damaged record")));
  // Nor is there a coder with so little or so much memory.
  for (uint32_t table_bits : {15U, 27U}) {
    ASSERT_OK_AND_ASSIGN(all, pack(table_bits));
    EXPECT_THAT(
        Rebuild(all.rest, all.record, H264Level::kDeep),
        StatusIs(absl::StatusCode::kDataLoss, HasSubstr("damaged record")));
  }
}

// More would take more memory than any stream is worth.
TEST(H264PackTest, ARecordHasOnlySoManySets) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.parameters.has_cabac = true;
  std::vector<uint8_t> sequence = SequencePayload(slice.sequence);
  TestPacker packer({});
  packer.Show(Unit(0x68, ParametersPayload(slice.parameters)));
  std::vector<uint8_t> unit =
      SmallSlice(slice, SliceHeader(slice, {}).Aligned(), random);
  // One place is the picture set's.
  constexpr size_t kMost = 4095;
  for (size_t i = 0; i < kMost + 5; ++i) {
    // Its flags and level change nothing.
    sequence[1] = static_cast<uint8_t>(i >> 8);
    sequence[2] = static_cast<uint8_t>(i);
    packer.Show(Unit(0x67, sequence));
    ASSERT_EQ(packer.Unit(unit), i < kMost);
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

TEST(H264PackTest, StreamsHaveSetsOfTheirOwn) {
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> high, ReadTestVideo("high"));
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> main, ReadTestVideo("main"));
  H264Stream one;
  H264Stream other;
  EXPECT_TRUE(one.IsLike(other));
  for (std::span<const uint8_t> unit : UnitsOf(high)) {
    uint32_t type = unit[0] & 31U;
    EXPECT_FALSE(one.Has(unit));
    EXPECT_EQ(one.Show(unit), type == 7 || type == 8);
    EXPECT_EQ(one.Has(unit), type == 7 || type == 8);
  }
  EXPECT_FALSE(one.IsLike(other));
  for (std::span<const uint8_t> unit : UnitsOf(main)) other.Show(unit);
  EXPECT_FALSE(one.IsLike(other));

  // Ids that no slice can name, and sets that are too long.
  std::vector<uint8_t> sequence = {100, 0, 40};
  for (uint32_t id : {31U, 32U}) {
    std::vector<uint8_t> payload = sequence;
    std::vector<uint8_t> rest = H264PayloadBits().Unsigned(id).Payload();
    payload.insert(payload.end(), rest.begin(), rest.end());
    EXPECT_EQ(other.Show(Unit(0x67, payload)), id == 31);
  }
  for (uint32_t id : {255U, 256U}) {
    EXPECT_EQ(other.Show(Unit(0x68, H264PayloadBits().Unsigned(id).Payload())),
              id == 255);
  }
  EXPECT_TRUE(other.Show(std::vector<uint8_t>(4096, 0x67)));
  EXPECT_FALSE(other.Show(std::vector<uint8_t>(4097, 0x67)));
}

// No byte of a header may be taken for one of its escapes, and no escape for a
// byte. No encoder at hand makes a header with one, so this one is made here.
TEST(H264PackTest, AHeaderMayHaveEscapes) {
  std::mt19937 random(1);
  H264ParameterSets::Slice slice;
  slice.sequence.width = 4;
  slice.sequence.height = 4;
  slice.sequence.frame_number_bits = 16;
  slice.sequence.order_bits = 16;
  slice.parameters.has_cabac = true;
  TestPacker packer({});
  packer.Unit(Unit(0x67, SequencePayload(slice.sequence)));
  packer.Unit(Unit(0x68, ParametersPayload(slice.parameters)));
  for (uint32_t number = 0; number < 10; ++number) {
    std::vector<uint8_t> payload =
        SliceHeader(slice, {.order = number}).Aligned();
    size_t header = payload.size();
    H264RandomElements in(slice, 16, /*are_wild=*/false, random);
    H264BitsOut bits(payload);
    H264Syntax out(bits, slice.header);
    ASSERT_TRUE(H264Walk(slice, in, out).Run());
    EXPECT_THAT(EscapeNal(std::span(payload).first(header)).size(), Gt(header));
    EXPECT_TRUE(packer.Unit(Unit(0x21, payload)));
  }
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(Rebuild(all.rest, all.record), IsOkAndHolds(all.file));
}

// Records that are stored have to stay readable, also long ones, which
// function_outputs_test does not have. If one changes, its function needs
// another version.
TEST(H264PackTest, TheRecordsNeverChange) {
  struct Known {
    std::string_view stream;
    H264Level level;
    std::string_view hash;
  };
  constexpr auto kKnown = std::to_array<Known>(
      {{"high", H264Level::kFast,
        "e8786c89a1f3b3bdb6631b34fffddb348b0f6550be6946a81fe66a1180c1489c"},
       {"high", H264Level::kSmall,
        "72e6c9334f8fff6d92b8ff3cffa25ab4cddfb6c8d850d2eb7ed21e27e816fa48"},
       {"high", H264Level::kDeep,
        "5a739f9d2ec070f86536350331ef86cb270858aa776d992d12e1c36827594b2a"},
       {"cavlc", H264Level::kFast,
        "20d0e1a77c30dac18696b21a01ecf9dac41371fc40c1e811cbfb2fd7148a1c60"},
       {"cavlc", H264Level::kSmall,
        "d453e2620422c07fce3568fecbadbd7143ec25dfd6841fb3773d158c444e715a"},
       {"cavlc", H264Level::kDeep,
        "7f908289a026a21e815fd200db4f451bac7b6e6e28af66d9fd71cf59ac07c0a1"}});
  for (const Known &known : kKnown) {
    ASSERT_OK_AND_ASSIGN(
        Packed all, PackStream(known.stream, {.usual_chunk = 20'000,
                                              .level = known.level}));
    Blake3 hash;
    hash.Update(bedrock::BlobOf(all.record));
    EXPECT_THAT(hash.Hex(), Eq(known.hash));
  }
}

TEST(H264PackTest, NothingComesFromNothing) {
  TestPacker packer({});
  ASSERT_OK_AND_ASSIGN(Packed all, packer.Finish());
  EXPECT_THAT(all.rest, IsEmpty());
  EXPECT_THAT(Rebuild("", all.record), IsOkAndHolds(""));
}

}  // namespace
}  // namespace refold
