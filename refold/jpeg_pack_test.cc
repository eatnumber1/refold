// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof: tried crux-llvm, which has no operator new, and packing and reading
// both allocate their chunks and models. What is proved of the steps in them is
// in core/proof/jpeg_*_proof.cc.
#include "refold/jpeg_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_writer.h"
#include "refold/stream_parts.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::SizeIs;

struct Packed {
  JpegLevel level = JpegLevel::kQuick;
  JpegPackFacts facts;
  std::string rest;
  std::string record;

  size_t size() const { return rest.size() + record.size(); }
};

absl::StatusOr<Packed> Pack(std::string_view file,
                            const JpegPackOptions &options = {},
                            std::optional<size_t> cores = std::nullopt) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Packed packed;
  packed.level = options.level;
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing,
                   Computing::Create(cores));
  ASSIGN_OR_RETURN(packed.facts, WriteJpegPack(*computing, options,
                                               *InMemory(file), rest, record));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(rest));
  ASSIGN_OR_RETURN(packed.rest, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(record));
  ASSIGN_OR_RETURN(packed.record, ReadAll(*bytes));
  return packed;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(const Packed &packed) {
  return OpenOwning(JpegPackFunctionOf(packed.level), "",
                    Own(InMemory(packed.rest), InMemory(packed.record)));
}

absl::StatusOr<std::string> Rebuild(const Packed &packed) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, Open(packed));
  return ReadAll(*file);
}

// Where the bytes of the first scan begin.
size_t ScanBegin(std::string_view file) {
  size_t scan = file.find("\xFF\xDA");
  return scan + 2 + static_cast<uint8_t>(file[scan + 2]) * 256U +
         static_cast<uint8_t>(file[scan + 3]);
}

class JpegPackLevelTest : public testing::TestWithParam<JpegLevel> {};
INSTANTIATE_TEST_SUITE_P(Levels, JpegPackLevelTest,
                         testing::Values(JpegLevel::kQuick, JpegLevel::kSmall));

TEST_P(JpegPackLevelTest, PicturesOfAnyKindComeBack) {
  constexpr uint32_t kWide = 320;
  std::vector<FakeJpeg> pictures = {
      {},
      // A row of these saves little, and has to save more than its chunk takes.
      {.width = kWide, .components = 1, .across = 1, .down = 1},
      // Which means nothing if it is the only component.
      {.width = kWide, .components = 1},
      {.across = 1, .down = 1},
      {.down = 1},
      {.across = 1},
      {.across = 4, .down = 1},
      {.components = 4, .across = 1, .down = 1},
      {.components = 4},
      {.quality = 100, .noise = 30},
      {.width = 1'600, .quality = 10},
      {.restart_interval = 1},
      {.restart_interval = 7},
      // More than the marker counts, and all rows but the last.
      {.across = 1, .down = 1, .restart_interval = 20},
      {.restart_interval = 1000},
      {.has_own_codes = true},
      {.comment = "By nobody"},
  };
  for (size_t i = 0; i < pictures.size(); ++i) {
    SCOPED_TRACE(i);
    std::string file = MakeJpeg(pictures[i]);
    // One chunk, and one for each row.
    for (size_t usual_chunk : {1U << 20, 1U}) {
      ASSERT_OK_AND_ASSIGN(
          Packed packed,
          Pack(file, {.level = GetParam(), .usual_chunk = usual_chunk}));
      EXPECT_THAT(packed.facts.pictures, Eq(1U));
      EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
      if (usual_chunk == 1) continue;
      // The whole scan is in the record.
      EXPECT_THAT(packed.rest, SizeIs(ScanBegin(file) + 2));
      EXPECT_THAT(packed.facts.scan_bytes,
                  Eq(file.size() - packed.rest.size()));
      EXPECT_THAT(packed.size(), Lt(file.size()));
    }
  }
}

// No proof: none was tried, as this runs threads, which crux-llvm does not
// have.
TEST(JpegPackTest, IsTheSameWithAnyNumberOfCores) {
  // 15 chunks.
  std::string file = MakeJpeg({.down = 1});
  JpegPackOptions options = {.usual_chunk = 1};
  ASSERT_OK_AND_ASSIGN(Packed one, Pack(file, options, 1));
  EXPECT_THAT(Rebuild(one), IsOkAndHolds(file));
  // Some are written before the last is read, and none.
  for (size_t cores : {4U, 64U}) {
    ASSERT_OK_AND_ASSIGN(Packed many, Pack(file, options, cores));
    EXPECT_TRUE(many.rest == one.rest && many.record == one.record) << cores;
  }
}

TEST(JpegPackTest, PicturesOfAnySizeComeBack) {
  for (uint32_t width : {1U, 8U, 15U, 16U, 17U, 33U}) {
    for (uint32_t height : {1U, 8U, 16U, 17U, 31U, 40U}) {
      std::string file = MakeJpeg(
          {.width = width, .height = height, .quality = 98, .noise = 60});
      ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
      EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file)) << width << height;
    }
  }
}

TEST_P(JpegPackLevelTest, APhotoTakesMuchLess) {
  std::string file = MakeJpeg({.width = 800, .height = 600});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.level = GetParam()}));
  EXPECT_THAT(packed.size(), Lt(file.size() * 80 / 100));
}

TEST(JpegPackTest, AnyPartCanBeReadAlone) {
  std::string file =
      "before" + MakeJpeg({.width = 300, .height = 300}) + "after";
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.usual_chunk = 2'000}));
  for (size_t offset = 0; offset < file.size(); offset += 1'331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(packed));
    size_t size = std::min<size_t>(file.size() - offset, 2'500);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(file.substr(offset, size)));
  }
}

TEST(JpegPackTest, PicturesAreFoundInOtherFiles) {
  std::mt19937 random(1);
  std::string noise;
  // The second is where one look at the file ends and the next begins.
  while (noise.size() < (size_t{1} << 20) - 200) {
    noise.push_back(static_cast<char>(random()));
  }
  // A thumbnail among the headers of a photo, as a camera has it.
  std::string thumbnail =
      MakeJpeg({.width = 96, .height = 72, .across = 1, .down = 1});
  std::string photo = MakeJpeg({.seed = 2, .comment = "Exif" + thumbnail});
  std::string file = absl::StrCat(noise, photo, "between", MakeJpeg({}),
                                  noise.substr(0, 1000));
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.pictures, Eq(3U));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
}

TEST(JpegPackTest, OthersStayAsTheyAre) {
  for (const std::string &file :
       {std::string(), std::string("text"), std::string(3'000'000, '\xFF'),
        MakeJpeg({.is_progressive = true}),
        MakeJpeg({}).substr(0, ScanBegin(MakeJpeg({})))}) {
    ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
    EXPECT_THAT(packed.facts.pictures, Eq(0U));
    EXPECT_THAT(packed.rest, Eq(file));
    EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
  }
}

TEST(JpegPackTest, WhatIsBeforeDamageIsPacked) {
  std::string file = MakeJpeg({.width = 300, .height = 300});
  size_t begin = ScanBegin(file);
  size_t middle = begin + (file.size() - begin) / 2;
  // Cut short.
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file.substr(0, middle)));
  EXPECT_THAT(packed.facts.scan_bytes, Gt((middle - begin) * 8 / 10));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file.substr(0, middle)));

  // A marker that is none in the middle, and other bytes anywhere.
  std::mt19937 random(1);
  for (int i = 0; i < 60; ++i) {
    std::string damaged = file;
    size_t place = begin + random() % (file.size() - begin);
    size_t count = 1 + random() % 3;
    for (size_t j = place; j < std::min(place + count, file.size()); ++j) {
      damaged[j] = i % 4 == 0 ? '\xFF' : static_cast<char>(random());
    }
    ASSERT_OK_AND_ASSIGN(packed, Pack(damaged, {.usual_chunk = 4'000}));
    EXPECT_THAT(Rebuild(packed), IsOkAndHolds(damaged)) << place;
  }
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(JpegPackLevelTest, ARowThatIsTooLongForAChunkStaysAsItIs) {
  uint64_t most = MostJpegChunk(GetParam());
  constexpr uint32_t kWidest = 65'500;
  constexpr uint32_t kTwoRows = 32;
  constexpr int kBest = 100;
  constexpr double kLoud = 400;
  // As much less as its chunks may have.
  auto width = static_cast<uint32_t>(kWidest * most / kMostQuickJpegChunk);
  // Two rows of blocks across, of which each is more than a chunk may have, or
  // together.
  for (int down : {4, 2}) {
    std::string file = MakeJpeg({.width = width,
                                 .height = kTwoRows,
                                 .across = 1,
                                 .down = down,
                                 .quality = kBest,
                                 .noise = kLoud});
    size_t rows = down == 4 ? 1 : 2;
    ASSERT_THAT((file.size() - 1'000) / rows, Gt(most / 2));
    ASSERT_OK_AND_ASSIGN(
        Packed packed, Pack(file, {.level = GetParam(), .usual_chunk = most}));
    EXPECT_THAT(packed.facts.pictures, Eq(rows - 1));
    ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(packed));
    EXPECT_TRUE(rebuilt == file);
  }
}

// One chunk could have all bytes and blocks of this, but not all numbers.
TEST(JpegPackTest, APictureWithTooManyNumbersForAChunkComesBack) {
  constexpr uint32_t kSide = 1'600;
  constexpr int kGood = 98;
  std::string file = MakeJpeg({.width = kSide,
                               .height = kSide,
                               .across = 1,
                               .down = 1,
                               .quality = kGood});
  constexpr uint64_t kMost = MostJpegChunk(JpegLevel::kQuick);
  ASSERT_THAT(file, SizeIs(Lt(kMost)));
  ASSERT_OK_AND_ASSIGN(
      Packed packed,
      Pack(file, {.usual_chunk = kMost, .usual_blocks = kMostJpegChunkBlocks}));
  EXPECT_THAT(packed.facts.pictures, Eq(1U));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(packed));
  EXPECT_TRUE(rebuilt == file);
}

// Not all programs fill the last byte with ones.
TEST(JpegPackTest, ScansThatEndInZerosComeBack) {
  int ends = 0;
  for (uint32_t seed = 0; seed < 8; ++seed) {
    for (uint32_t restart_interval : {0U, 10U}) {
      std::string file =
          MakeJpeg({.seed = seed, .restart_interval = restart_interval});
      size_t last = file.size() - 3;
      size_t scan = file.size() - ScanBegin(file) - 2;
      // Each marker of the scan, and the end.
      for (size_t i = ScanBegin(file); i + 1 < file.size(); ++i) {
        if (file[i] != '\xFF' || file[i + 1] == '\0') continue;
        auto byte = static_cast<uint8_t>(file[i - 1]);
        // At most those bits that are ones at the end, as a guess.
        if (byte != 0 && (byte & 1U) != 0)
          file[i - 1] = static_cast<char>(byte - 1);
      }
      ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
      EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file)) << last;
      if (packed.facts.scan_bytes == scan) ++ends;
    }
  }
  // Where one bit was filled.
  EXPECT_THAT(ends, Gt(0));
}

TEST_P(JpegPackLevelTest, DamageShows) {
  std::string file = MakeJpeg({});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.level = GetParam()}));
  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  std::mt19937 random(1);
  for (int i = 0; i < 100; ++i) {
    Packed other = packed;
    std::string &part = i % 2 == 0 ? other.rest : other.record;
    part[random() % part.size()] ^= static_cast<char>(1 + random() % 255);
    EXPECT_THAT(Rebuild(other), damaged) << i;
  }
  EXPECT_THAT(OpenOwning(JpegPackFunctionOf(GetParam()), "p",
                         Own(InMemory(packed.rest), InMemory(packed.record))),
              damaged);
  EXPECT_THAT(OpenOwning(JpegPackFunctionOf(GetParam()), "",
                         Own(InMemory(packed.rest))),
              damaged);
}

// A record of one chunk whose table is right, and that says anything.
absl::StatusOr<std::string> Forged(size_t contents_size, size_t packed_size,
                                   std::string_view record) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter table(file);
  RETURN_IF_ERROR(
      table.Add(0, contents_size, std::vector<uint8_t>(packed_size), record));
  RETURN_IF_ERROR(table.Finish("").status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

// `packed` with so many more numbers said to be in each chunk than there are.
absl::StatusOr<Packed> Miscounted(Packed packed, uint64_t more) {
  std::unique_ptr<const Bytes> contents = InMemory(packed.rest);
  std::unique_ptr<const Bytes> record = InMemory(packed.record);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents.get(), *record));
  ASSIGN_OR_RETURN(std::string file, Rebuild(packed));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(out);
  for (uint64_t i = 0; i < table->count(); ++i) {
    ASSIGN_OR_RETURN(Chunk chunk, table->ChunkAt(i));
    ASSIGN_OR_RETURN(std::string said, table->RecordOf(chunk));
    ASSIGN_OR_RETURN(
        std::vector<uint8_t> headers,
        ReadPart(*contents, chunk.contents_offset, chunk.contents_size));
    if (std::optional<JpegScan> scan = ReadJpegHeaders(headers);
        scan.has_value() && !said.empty()) {
      Decoder decoder = {.left = said};
      std::optional<JpegRows> rows =
          JpegRows::TakeFrom(packed.level, scan->layout, decoder);
      if (!rows.has_value()) {
        return bedrock::InternalErrorBuilder() << "no rows";
      }
      std::string coded(decoder.left);
      rows->numbers += more;
      said.clear();
      rows->AppendTo(scan->layout, said);
      said += coded;
    }
    RETURN_IF_ERROR(writer.Add(chunk.contents_offset, chunk.contents_size,
                               bedrock::BlobOf(std::string_view(file).substr(
                                   chunk.packed_offset, chunk.packed_size)),
                               said));
  }
  RETURN_IF_ERROR(writer.Finish("").status());
  ASSIGN_OR_RETURN(record, BorrowFile(out));
  ASSIGN_OR_RETURN(packed.record, ReadAll(*record));
  return packed;
}

// Or a read could take longer than what is calculated from it, for which
// JpegModelTest.NoMoreNumbersAreCodedThanAreLeft has the other half.
// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(JpegPackLevelTest, AWrongCountOfNumbersIsRefused) {
  std::string file = MakeJpeg({});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.level = GetParam()}));
  ASSERT_OK_AND_ASSIGN(Packed same, Miscounted(packed, 0));
  EXPECT_THAT(Rebuild(same), IsOkAndHolds(file));
  for (uint64_t more : {uint64_t{1}, ~uint64_t{0}}) {
    ASSERT_OK_AND_ASSIGN(Packed other, Miscounted(packed, more));
    EXPECT_THAT(Rebuild(other), StatusIs(absl::StatusCode::kDataLoss)) << more;
  }
}

// The cost of a read has a limit, whatever a record says.
// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(JpegPackLevelTest, ChunksThatAreTooLargeAreRefused) {
  uint64_t most = MostJpegChunk(GetParam());
  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  std::string zeros(most + 1, '\0');
  ASSERT_OK_AND_ASSIGN(std::string record, Forged(most, most, ""));
  EXPECT_THAT(
      Rebuild(
          {.level = GetParam(), .facts = {}, .rest = zeros, .record = record}),
      IsOkAndHolds(zeros.substr(1)));
  ASSERT_OK_AND_ASSIGN(record, Forged(most + 1, most + 1, ""));
  EXPECT_THAT(
      Rebuild(
          {.level = GetParam(), .facts = {}, .rest = zeros, .record = record}),
      damaged);
  ASSERT_OK_AND_ASSIGN(record, Forged(most + 1, 1, ""));
  EXPECT_THAT(
      Rebuild(
          {.level = GetParam(), .facts = {}, .rest = zeros, .record = record}),
      damaged);
  ASSERT_OK_AND_ASSIGN(record, Forged(0, most + 1, "record"));
  EXPECT_THAT(
      Rebuild(
          {.level = GetParam(), .facts = {}, .rest = zeros, .record = record}),
      damaged);
  ASSERT_OK_AND_ASSIGN(record, Forged(0, 1, zeros));
  EXPECT_THAT(
      Rebuild(
          {.level = GetParam(), .facts = {}, .rest = zeros, .record = record}),
      damaged);
}

TEST_P(JpegPackLevelTest, RowsThatThereCannotBeAreRefused) {
  JpegLayout layout = {.mcus_across = 1000,
                       .mcu_rows = 300,
                       .components = std::vector<JpegComponent>(1)};
  constexpr uint64_t kNumbers = 100'000;
  JpegRows good = {.first_row = 200,
                   .rows = 100,
                   .numbers = kNumbers,
                   .state = {},
                   .table_bits = 14};
  auto is_taken = [&](const JpegRows &rows) {
    std::string record;
    rows.AppendTo(layout, record);
    Decoder decoder = {.left = record};
    return JpegRows::TakeFrom(GetParam(), layout, decoder).has_value();
  };
  EXPECT_TRUE(is_taken(good));
  JpegRows most = good;
  most.numbers = kMostJpegChunkNumbers;
  EXPECT_TRUE(is_taken(most));
  std::vector<JpegRows> bad(8, good);
  bad[0].first_row = layout.mcu_rows;
  bad[1].rows = 0;
  bad[2].rows = 101;
  bad[3].table_bits = 9;
  bad[4].table_bits = GetParam() == JpegLevel::kSmall ? 21 : 15;
  bad[5].state.left = {.bits = 0, .count = 8};
  bad[6].state.left = {.bits = 4, .count = 2};
  // More blocks than a chunk may have.
  bad[7].first_row = 0;
  bad[7].rows = (kMostJpegChunkBlocks / layout.mcus_across) + 1;
  bad[7].numbers = kMostJpegChunkNumbers;
  // Fewer numbers than blocks, and more than a chunk may have.
  for (uint64_t numbers : {kNumbers - 1, kMostJpegChunkNumbers + 1}) {
    bad.push_back(good);
    bad.back().numbers = numbers;
  }
  for (size_t i = 0; i < bad.size(); ++i) EXPECT_FALSE(is_taken(bad[i])) << i;
  std::string record;
  good.AppendTo(layout, record);
  record.pop_back();
  Decoder decoder = {.left = record};
  EXPECT_FALSE(JpegRows::TakeFrom(GetParam(), layout, decoder).has_value());
}

}  // namespace
}  // namespace refold
