// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps are proved: refold/core/proof/jpeg_part_step_proof.cc and
// jpeg_run_ends_proof.cc. A proof that one block comes back through
// WriteJpegPart and ReadJpegPart, which every test here needs, was tried and is
// not to be had yet. As clang makes them they have llvm.usub.sat, which
// crux-llvm 0.12 does not know. Without clang's optimizer crux follows them to
// the end, but refuses a difference of pointers in JpegBitsIn::End and a load
// in JpegRunRule::LengthAt. And no proof says which files the library writes,
// how small they get or what a disk does.
#include "refold/jpeg_scans.h"

#include <algorithm>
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
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_part_reader.h"
#include "refold/jpeg_part_scan.h"
#include "refold/jpeg_part_step.h"
#include "refold/jpeg_plain_scan.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scans_writer.h"
#include "refold/jpeg_writer.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;
using ::testing::Ne;
using ::testing::SizeIs;

struct Packed {
  JpegScansFacts facts;
  std::string rest;
  std::string record;
};

// An error if a chunk does not come out again, which the file would not show.
absl::StatusOr<Packed> Pack(std::string_view file,
                            const JpegPackOptions &options = {}) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Packed packed;
  ASSIGN_OR_RETURN(packed.facts,
                   WriteJpegScans({.pack = options, .least_scan_bytes = 0},
                                  *InMemory(file), rest, record));
  if (packed.facts.failed_chunks != 0) {
    return absl::InternalError("chunks that do not come out again");
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(rest));
  ASSIGN_OR_RETURN(packed.rest, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(record));
  ASSIGN_OR_RETURN(packed.record, ReadAll(*bytes));
  return packed;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(const Packed &packed) {
  return OpenOwning(JpegScansFunction(), "",
                    Own(InMemory(packed.rest), InMemory(packed.record)));
}

absl::StatusOr<std::string> Rebuild(const Packed &packed) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, Open(packed));
  return ReadAll(*file);
}

struct Stored {
  std::string rest;
  std::string record;
};

// The rest, with its one scan as jpeg-pack stores it.
absl::StatusOr<Stored> Store(const Packed &packed,
                             const JpegPackOptions &options = {}) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor rest,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  RETURN_IF_ERROR(
      WriteJpegPack(*computing, options, *InMemory(packed.rest), rest, record)
          .status());
  Stored stored;
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(rest));
  ASSIGN_OR_RETURN(stored.rest, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(record));
  ASSIGN_OR_RETURN(stored.record, ReadAll(*bytes));
  return stored;
}

size_t Count(std::string_view file, std::string_view marker) {
  size_t count = 0;
  for (size_t i = file.find(marker); i != std::string_view::npos;
       i = file.find(marker, i + 1)) {
    ++count;
  }
  return count;
}

TEST(JpegScansTest, PicturesOfAnyKindComeBack) {
  std::vector<FakeJpeg> pictures = {
      {.is_progressive = true},
      {.components = 1, .across = 1, .down = 1, .is_progressive = true},
      {.components = 1, .is_progressive = true},
      {.across = 1, .down = 1, .is_progressive = true},
      {.down = 1, .is_progressive = true},
      {.across = 4, .down = 1, .is_progressive = true},
      {.components = 4, .is_progressive = true},
      {.quality = 100, .noise = 30, .is_progressive = true},
      // Runs of the most blocks that there may be.
      {.width = 3'000, .height = 1'100, .quality = 3, .is_progressive = true},
      {.restart_interval = 1, .is_progressive = true},
      {.restart_interval = 7, .is_progressive = true},
      {.across = 1, .down = 1, .restart_interval = 33, .is_progressive = true},
      {.is_progressive = true, .comment = "By nobody"},
      {.has_scan_each = true},
      {.across = 1, .down = 1, .restart_interval = 9, .has_scan_each = true},
      {.has_own_codes = true, .has_scan_each = true},
  };
  for (size_t i = 0; i < pictures.size(); ++i) {
    SCOPED_TRACE(i);
    std::string file = MakeJpeg(pictures[i]);
    ASSERT_THAT(Count(file, "\xFF\xDA"), Gt(1U));
    // One chunk, and at least one for each row.
    for (size_t usual_chunk : {1U << 20, 1U}) {
      ASSERT_OK_AND_ASSIGN(Packed packed,
                           Pack(file, {.usual_chunk = usual_chunk}));
      EXPECT_THAT(packed.facts.pictures, Eq(1U));
      // All but the end of the file, what it begins with and its first tables.
      EXPECT_THAT(packed.facts.scan_bytes, Gt(file.size() - 250));
      // What a small chunk has to say may be longer than its bytes.
      if (usual_chunk != 1) {
        EXPECT_THAT(Count(packed.rest, "\xFF\xDA"), Eq(1U));
      }
      ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(packed));
      EXPECT_TRUE(rebuilt == file);
    }
  }
}

TEST(JpegScansTest, PicturesOfAnySizeComeBack) {
  for (uint32_t width : {1U, 8U, 15U, 16U, 17U, 33U}) {
    for (uint32_t height : {1U, 8U, 16U, 17U, 31U, 40U}) {
      for (bool is_progressive : {false, true}) {
        std::string file = MakeJpeg({.width = width,
                                     .height = height,
                                     .quality = 98,
                                     .noise = 60,
                                     .is_progressive = is_progressive,
                                     .has_scan_each = !is_progressive});
        ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.usual_chunk = 1}));
        EXPECT_THAT(packed.facts.pictures, Eq(1U));
        EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file)) << width << height;
      }
    }
  }
}

// The same picture, whose runs are cut otherwise than its library does.
absl::StatusOr<std::string> WithRuns(std::string_view file, uint32_t most,
                                     uint32_t every) {
  std::span<const uint8_t> bytes = bedrock::BlobOf(file);
  // Any symbol, in 8 or 9 bits.
  std::string codes = {'\0',   '\0', '\0', '\0', '\0', '\0', '\0', '\x80',
                       '\x80', '\0', '\0', '\0', '\0', '\0', '\0', '\0'};
  for (int i = 0; i < 256; ++i) codes.push_back(static_cast<char>(i));
  std::string tables;
  for (char place : {'\x10', '\x11'}) {
    absl::StrAppend(&tables, "\xFF\xC4\x01\x13", std::string(1, place), codes);
  }
  JpegHeaders headers;
  std::vector<JpegMcuRow> rows;
  std::string result(file.substr(0, 2));
  size_t at = 2;
  std::vector<std::pair<JpegPartScan, JpegPartRead>> scans;
  std::vector<std::string> before(1);
  while (std::optional<JpegSegment> segment =
             ReadJpegSegment(bytes.subspan(at))) {
    if (!headers.Take(*segment)) return absl::InternalError("headers");
    absl::StrAppend(&before.back(), file.substr(at, segment->size));
    at += segment->size;
    if (segment->marker != kJpegScanMarker) continue;
    if (rows.empty()) {
      rows.assign(headers.Layout().mcu_rows, JpegMcuRow(headers.Layout()));
    }
    // Between the segment and what is before it.
    before.back().insert(before.back().size() - segment->size, tables);
    ASSIGN_OR_RETURN(std::optional<JpegPartRead> read,
                     ReadJpegPart(headers.scan(), headers.Layout(), true,
                                  *InMemory(file), at, rows));
    if (!read.has_value()) return absl::InternalError("scan");
    at = read->end;
    scans.emplace_back(headers.scan(), *std::move(read));
    before.emplace_back();
  }
  JpegHuffmanCode any;
  if (!any.Set(bedrock::BlobOf(codes).first(16),
               bedrock::BlobOf(codes).last(256), 0xFF)) {
    return absl::InternalError("codes");
  }
  for (size_t i = 0; i < scans.size(); ++i) {
    auto &[scan, read] = scans[i];
    JpegRuns runs = {.most = most, .last = 0, .others = {}};
    if (scan.first != 0) {
      for (JpegPartScan::Component &component : scan.components) {
        component.other_code = any;
      }
      // Cuts some in two.
      for (size_t j = 0; j < read.runs.size(); j += every) {
        const JpegRun &run = read.runs[j];
        if (run.length < 2 || run.length > most) continue;
        runs.others.push_back({.block = run.block, .length = 1});
      }
    }
    JpegPartState state;
    std::vector<uint8_t> packed;
    if (!WriteJpegPart(scan, headers.Layout(), {.first_row = 0, .rows = rows},
                       runs, state, packed)) {
      return absl::InternalError("written");
    }
    absl::StrAppend(&result, before[i],
                    std::string(packed.begin(), packed.end()));
  }
  return absl::StrCat(result, file.substr(at));
}

TEST(JpegScansTest, MoreScansThanAChunkHasComeBack) {
  std::string file = MakeJpeg({.is_progressive = true});
  // The one that has the last bit of the first numbers. Again it adds nothing.
  size_t end = file.find(std::string("\0\0\x10", 3)) + 3;
  size_t begin = file.rfind("\xFF\xDA", end);
  end = file.find("\xFF\xC4", end);
  std::string scan = file.substr(begin, end - begin);
  for (size_t i = 0; i < kMostScansInChunk; ++i) file.insert(end, scan);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.scan_bytes, Gt(file.size() - 250));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
}

TEST(JpegScansTest, RunsMayEndAnywhere) {
  // Its last scans have many runs, some with more bits than the library keeps.
  std::string file = MakeJpeg({.width = 400,
                               .height = 300,
                               .quality = 90,
                               .noise = 5,
                               .is_progressive = true});
  for (uint32_t most : {1U, 7U, kMostJpegRun}) {
    for (uint32_t every : {3U, 1'000'000U}) {
      ASSERT_OK_AND_ASSIGN(std::string other, WithRuns(file, most, every));
      ASSERT_THAT(other, Ne(file));
      for (size_t usual_chunk : {1U << 20, 5'000U}) {
        ASSERT_OK_AND_ASSIGN(Packed packed,
                             Pack(other, {.usual_chunk = usual_chunk}));
        EXPECT_THAT(packed.facts.scan_bytes, Gt(other.size() - 400));
        EXPECT_THAT(Rebuild(packed), IsOkAndHolds(other));
        // One rule is enough, unless some end elsewhere.
        if (every > 3 && usual_chunk > 5'000) {
          EXPECT_THAT(packed.record, SizeIs(Lt(10'000U)));
        }
      }
    }
  }
}

TEST(JpegScansTest, APhotoTakesMuchLess) {
  std::string file =
      MakeJpeg({.width = 800, .height = 600, .is_progressive = true});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  ASSERT_OK_AND_ASSIGN(Stored stored, Store(packed));
  EXPECT_THAT(packed.record.size() + stored.rest.size() + stored.record.size(),
              Lt(file.size() * 85 / 100));
}

// To make a chunk of the one scan takes long, so no chunk takes two of them.
TEST(JpegScansTest, AChunkTakesOneChunkOfTheOneScan) {
  std::string file = MakeJpeg(
      {.width = 640, .height = 480, .quality = 95, .is_progressive = true});
  JpegPackOptions options = {.usual_chunk = 8'000};
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, options));
  ASSERT_OK_AND_ASSIGN(Stored stored, Store(packed, options));
  std::unique_ptr<const Bytes> contents = InMemory(packed.rest);
  std::unique_ptr<const Bytes> choices = InMemory(packed.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> scans,
                       ChunkTable::Open(contents.get(), *choices));
  std::unique_ptr<const Bytes> plain_contents = InMemory(stored.rest);
  std::unique_ptr<const Bytes> plain_choices = InMemory(stored.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> plain,
                       ChunkTable::Open(plain_contents.get(), *plain_choices));
  size_t made = 0;
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> scan_chunks, AllChunks(*scans));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> plain_chunks, AllChunks(*plain));
  for (const Chunk &chunk : scan_chunks) {
    if (chunk.record_size == 0) continue;
    ++made;
    size_t taken = 0;
    uint64_t begin = 0;
    for (const Chunk &one : plain_chunks) {
      uint64_t end = begin + one.packed_size;
      if (begin < chunk.contents_offset + chunk.contents_size &&
          chunk.contents_offset < end) {
        ++taken;
      }
      begin = end;
    }
    EXPECT_THAT(taken, Eq(1U)) << chunk.contents_offset;
  }
  EXPECT_THAT(made, Gt(20U));
}

TEST(JpegScansTest, AnyPartCanBeReadAlone) {
  std::string file = absl::StrCat(
      "before", MakeJpeg({.width = 300, .height = 300, .is_progressive = true}),
      "after");
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file, {.usual_chunk = 4'000}));
  std::unique_ptr<const Bytes> rest = InMemory(packed.rest);
  std::unique_ptr<const Bytes> choices = InMemory(packed.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(rest.get(), *choices));
  EXPECT_THAT(table->count(), Gt(20U));
  for (size_t offset = 0; offset < file.size(); offset += 1'331) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> opened, Open(packed));
    size_t size = std::min<size_t>(file.size() - offset, 2'500);
    EXPECT_THAT(ReadText(*opened, offset, size),
                IsOkAndHolds(file.substr(offset, size)));
  }
}

TEST(JpegScansTest, PicturesAreFoundInOtherFiles) {
  std::string thumbnail = MakeJpeg({.width = 96, .height = 72});
  std::string file = absl::StrCat(
      std::string(3'000, 'x'),
      MakeJpeg({.is_progressive = true, .comment = "Exif" + thumbnail}),
      "between", MakeJpeg({.seed = 2, .is_progressive = true}),
      MakeJpeg({.seed = 3}), "after");
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.pictures, Eq(2U));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
}

TEST(JpegScansTest, OthersStayAsTheyAre) {
  std::string progressive = MakeJpeg({.is_progressive = true});
  for (const std::string &file :
       {std::string(), std::string("text"), std::string(3'000'000, '\xFF'),
        MakeJpeg({}),
        progressive.substr(0, progressive.find("\xFF\xDA") + 20)}) {
    ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
    EXPECT_THAT(packed.facts.pictures, Eq(0U));
    EXPECT_THAT(packed.rest, Eq(file));
    EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
  }
}

TEST(JpegScansTest, ScansBeforeDamageAreTaken) {
  std::string file =
      MakeJpeg({.width = 300, .height = 300, .is_progressive = true});
  // In the middle of the last scan.
  size_t last = file.rfind("\xFF\xDA");
  std::string cut = file.substr(0, last + (file.size() - last) / 2);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(cut));
  EXPECT_THAT(packed.facts.pictures, Eq(1U));
  EXPECT_THAT(packed.facts.scan_bytes, Gt(last - 400));
  EXPECT_THAT(packed.facts.scan_bytes, Lt(last));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(cut));

  std::mt19937 random(1);
  for (int i = 0; i < 150; ++i) {
    std::string damaged = file;
    size_t place = random() % file.size();
    size_t count = 1 + random() % 3;
    for (size_t j = place; j < std::min(place + count, file.size()); ++j) {
      damaged[j] = i % 4 == 0 ? '\xFF' : static_cast<char>(random());
    }
    ASSERT_OK_AND_ASSIGN(packed, Pack(damaged, {.usual_chunk = 8'000}));
    EXPECT_THAT(Rebuild(packed), IsOkAndHolds(damaged)) << place;
  }
}

TEST(JpegScansTest, DamageShows) {
  std::string file = MakeJpeg({.is_progressive = true});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  std::mt19937 random(1);
  size_t wrong = 0;
  for (int i = 0; i < 400; ++i) {
    Packed other = packed;
    std::string &part = i % 2 == 0 ? other.rest : other.record;
    part[random() % part.size()] ^= static_cast<char>(1 + random() % 255);
    absl::StatusOr<std::string> rebuilt = Rebuild(other);
    // The headers of the one scan do not matter here.
    if (rebuilt.ok()) {
      EXPECT_TRUE(*rebuilt == file) << i;
    } else {
      EXPECT_THAT(rebuilt, damaged) << i;
      ++wrong;
    }
  }
  EXPECT_THAT(wrong, Gt(300U));
  EXPECT_THAT(OpenOwning(JpegScansFunction(), "p",
                         Own(InMemory(packed.rest), InMemory(packed.record))),
              damaged);
  EXPECT_THAT(OpenOwning(JpegScansFunction(), "", Own(InMemory(packed.rest))),
              damaged);
}

// A grey progressive picture without any light in it. A 0 says that a first
// number is as the one before it, or that a block ends, and "10" that so many
// more do as the next 14 bits say.
std::string BlankHeaders(uint32_t blocks_across, uint32_t blocks_down) {
  auto two = [](uint32_t number) {
    return std::string{static_cast<char>(number >> 8),
                       static_cast<char>(number & 0xFF)};
  };
  std::string counts(14, '\0');
  return absl::StrCat(
      "\xFF\xDB", two(67), std::string(1, '\0'), std::string(64, '\1'),
      "\xFF\xC2", two(11), "\x08", two(blocks_down * 8), two(blocks_across * 8),
      std::string("\1\1\x11\0", 4), "\xFF\xC4", two(20),
      std::string("\0\1\0", 3), counts, std::string(1, '\0'), "\xFF\xC4",
      two(21), "\x10\1\1", counts, std::string("\0\xE0", 2));
}
std::string BlankScan(uint8_t first, uint8_t last, uint8_t bits) {
  return {'\xFF',
          '\xDA',
          '\0',
          '\x08',
          '\1',
          '\1',
          '\0',
          static_cast<char>(first),
          static_cast<char>(last),
          static_cast<char>(bits)};
}
// All blocks have a code of their own in both scans.
std::string BlankPicture(uint32_t blocks_across, uint32_t blocks_down) {
  std::string zeros(size_t{blocks_across} * blocks_down / 8, '\0');
  return absl::StrCat("\xFF\xD8", BlankHeaders(blocks_across, blocks_down),
                      BlankScan(0, 0, 0), zeros, BlankScan(1, 63, 0), zeros,
                      "\xFF\xD9");
}

// It takes a moment, though each block could begin a run of very many.
TEST(JpegScansTest, LargePicturesUpToALimitAreTaken) {
  std::string file = BlankPicture(2048, 1024);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.pictures, Eq(1U));
  EXPECT_THAT(packed.facts.scan_bytes, Gt(file.size() - 80));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(packed));
  EXPECT_TRUE(rebuilt == file);

  ASSERT_OK_AND_ASSIGN(packed, Pack(BlankPicture(2048, 1025)));
  EXPECT_THAT(packed.facts.pictures, Eq(0U));
}

TEST(JpegScansTest, SmallPicturesAreLeft) {
  std::string file =
      MakeJpeg({.width = 64, .height = 64, .is_progressive = true});
  ASSERT_THAT(file.size(), Lt(4'000U));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor rest,
                       OpenBytes("", testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor record,
                       OpenBytes("", testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(JpegScansFacts facts,
                       WriteJpegScans({}, *InMemory(file), rest, record));
  EXPECT_THAT(facts.pictures, Eq(0U));
}

// A scan of some 30 bytes that goes over all blocks costs time.
TEST(JpegScansTest, NotAllScansOfHardlyAnyBytesAreTaken) {
  // 2^18 blocks: eight runs of 32,767, and eight blocks.
  std::string scan = BlankScan(1, 63, 0x10);
  for (int i = 0; i < 8; ++i) scan += std::string("\xBF\xFF\0", 3);
  scan.push_back('\0');
  std::string file = BlankPicture(512, 512);
  file.resize(file.size() - 2);
  size_t usual = file.size();
  for (int i = 0; i < 200; ++i) file += scan;
  file += "\xFF\xD9";
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.scan_bytes, Gt(usual + 20 * scan.size()));
  EXPECT_THAT(packed.facts.scan_bytes, Lt(usual + 100 * scan.size()));
  ASSERT_OK_AND_ASSIGN(std::string rebuilt, Rebuild(packed));
  EXPECT_TRUE(rebuilt == file);
}

// Each scan may add a bit to the first numbers, until they are more than a
// picture has.
TEST(JpegScansTest, NumbersThatAreTooLargeAreLeft) {
  // Blocks with 2,000 and 4,000 and then `value`, one bit in each scan.
  auto picture = [](uint32_t value) {
    std::string file = "\xFF\xD8" + BlankHeaders(512, 32);
    file += BlankScan(0, 0, 13) + std::string(512 * 32 / 8, '\0');
    for (uint32_t low = 13; low-- > 0;) {
      std::string bytes;
      uint32_t byte = 0;
      for (uint32_t i = 0; i < 512 * 32; ++i) {
        uint32_t x = i % 512;
        uint32_t number = x == 0 ? 2'000 : x == 1 ? 4'000 : value;
        byte = (byte << 1 | (number >> low & 1)) & 0xFF;
        if (i % 8 != 7) continue;
        bytes.push_back(static_cast<char>(byte));
        if (byte == 0xFF) bytes.push_back('\0');
      }
      file += BlankScan(0, 0, static_cast<uint8_t>((low + 1) << 4 | low));
      file += bytes;
    }
    return file + "\xFF\xD9";
  };
  std::string file = picture(4'095);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  EXPECT_THAT(packed.facts.pictures, Eq(1U));
  EXPECT_THAT(packed.facts.scan_bytes, Gt(file.size() - 80));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));

  file = picture(5'000);
  ASSERT_OK_AND_ASSIGN(packed, Pack(file));
  EXPECT_THAT(Rebuild(packed), IsOkAndHolds(file));
}

// A record of some rows of 1,024 empty blocks, with a scan of the first numbers
// and `scans` of the others. Its contents are in `contents`.
std::string BlankRecord(uint32_t rows, size_t scans, const JpegRuns &runs,
                        std::string &contents) {
  // The picture goes on behind them.
  std::string headers = BlankHeaders(1'024, 512);
  JpegHeaders read;
  std::string record;
  AppendShortNumber(record, 0);
  AppendShortNumber(record, rows);
  AppendShortNumber(record, 0);
  for (size_t i = 0; i <= scans; ++i) {
    headers += i == 0 ? BlankScan(0, 0, 0) : BlankScan(1, 63, 0x10);
    std::span<const uint8_t> left = bedrock::BlobOf(headers);
    while (std::optional<JpegSegment> segment = ReadJpegSegment(left)) {
      EXPECT_TRUE(read.Take(*segment));
      left = left.subspan(segment->size);
    }
    JpegScanRecord one = {.headers = std::exchange(headers, {}),
                          .printed = 0,
                          .state = {},
                          .runs = i == 0 ? JpegRuns() : runs};
    one.AppendTo(read.scan(), record);
  }
  // Each block is 00 1010: no first number, and no others.
  std::vector<uint8_t> plain;
  JpegScan scan = PlainJpegScan(read.Layout());
  scan.layout.mcu_rows = 1;
  JpegMcuRow row(scan.layout);
  for (uint32_t i = 0; i < rows; ++i) {
    if (i != 0) plain.insert(plain.end(), {0xFF, 0xD0});
    JpegScanState state;
    EXPECT_TRUE(WriteJpegRow(scan, 0, row, state, plain));
  }
  contents.assign(plain.begin(), plain.end());
  return record;
}

// The cost of a read has a limit, whatever a record says.
TEST(JpegScansTest, ChunksOfTooManyBlocksOrScansAreRefused) {
  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  constexpr uint64_t kMost = kMostJpegScansChunk;
  std::string contents;
  JpegRuns runs = {.most = kMostJpegRun, .last = 1, .others = {}};
  std::string record = BlankRecord(256, 1, runs, contents);
  EXPECT_THAT(MakeJpegScans(contents, record, kMost), IsOk());
  record = BlankRecord(257, 1, runs, contents);
  EXPECT_THAT(MakeJpegScans(contents, record, kMost), damaged);

  // Many blocks could begin a run that goes on behind the rows.
  record = BlankRecord(64, kMostScansInChunk - 1, runs, contents);
  EXPECT_THAT(MakeJpegScans(contents, record, kMost), IsOk());
  record = BlankRecord(64, kMostScansInChunk, runs, contents);
  EXPECT_THAT(MakeJpegScans(contents, record, kMost), damaged);
  // Runs of no blocks.
  runs.most = 0;
  record = BlankRecord(64, 1, runs, contents);
  EXPECT_THAT(MakeJpegScans(contents, record, kMost), damaged);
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

TEST(JpegScansTest, ChunksThatAreTooLargeAreRefused) {
  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  constexpr uint64_t kMost = kMostJpegScansChunk;
  std::string zeros(kMost + 1, '\0');
  ASSERT_OK_AND_ASSIGN(std::string record, Forged(kMost, kMost, ""));
  EXPECT_THAT(Rebuild({.facts = {}, .rest = zeros, .record = record}),
              IsOkAndHolds(zeros.substr(1)));
  ASSERT_OK_AND_ASSIGN(record, Forged(kMost + 1, kMost + 1, ""));
  EXPECT_THAT(Rebuild({.facts = {}, .rest = zeros, .record = record}), damaged);
}

TEST(JpegScansTest, RecordsOfWhatThereCannotBeAreRefused) {
  std::string file = MakeJpeg({.is_progressive = true});
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(file));
  std::unique_ptr<const Bytes> rest = InMemory(packed.rest);
  std::unique_ptr<const Bytes> choices = InMemory(packed.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(rest.get(), *choices));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, AllChunks(*table));
  auto chunk = std::ranges::find_if(
      chunks, [](const Chunk &one) { return one.record_size != 0; });
  ASSERT_TRUE(chunk != chunks.end());
  ASSERT_OK_AND_ASSIGN(std::string record, table->RecordOf(*chunk));
  std::string contents =
      packed.rest.substr(chunk->contents_offset, chunk->contents_size);
  EXPECT_THAT(MakeJpegScans(contents, record, chunk->packed_size),
              IsOkAndHolds(SizeIs(chunk->packed_size)));

  auto damaged = StatusIs(absl::StatusCode::kDataLoss);
  // More bytes, and fewer rows in the contents.
  EXPECT_THAT(MakeJpegScans(contents, record, chunk->packed_size - 1), damaged);
  EXPECT_THAT(MakeJpegScans(contents.substr(0, 100), record, 1 << 20), damaged);
  EXPECT_THAT(MakeJpegScans("", "", 1 << 20), damaged);
  for (size_t size = 0; size < record.size(); size += 7) {
    // It may end between two scans.
    absl::StatusOr<std::vector<uint8_t>> made =
        MakeJpegScans(contents, record.substr(0, size), 1 << 20);
    if (made.ok()) {
      EXPECT_THAT(*made, SizeIs(Lt(chunk->packed_size)));
    } else {
      EXPECT_THAT(made, damaged);
    }
  }
  // Rows that the picture does not have, or none.
  for (const std::string &rows :
       {std::string("\x01"), std::string("\x08"), std::string("\x7F")}) {
    std::string other = record;
    other.replace(0, 1, rows);
    EXPECT_THAT(MakeJpegScans(contents, other, 1 << 20), damaged);
    other = record;
    other.replace(1, 1, rows == "\x08" ? std::string(1, '\0') : "\x09");
    EXPECT_THAT(MakeJpegScans(contents, other, 1 << 20), damaged);
  }
  // Any record gives an error or bytes, and nothing worse.
  std::mt19937 random(1);
  for (int i = 0; i < 3'000; ++i) {
    std::string other = record;
    other[random() % other.size()] ^= static_cast<char>(1 + random() % 255);
    absl::StatusOr<std::vector<uint8_t>> made =
        MakeJpegScans(contents, other, 1 << 20);
    if (!made.ok()) {
      EXPECT_THAT(made, damaged);
    }
  }
}

}  // namespace
}  // namespace refold
