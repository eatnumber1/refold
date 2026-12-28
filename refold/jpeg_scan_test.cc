// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scan.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/answers.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Optional;
using ::testing::SizeIs;

std::string Bytes(std::initializer_list<int> bytes) {
  std::string result;
  for (int byte : bytes) result.push_back(static_cast<char>(byte));
  return result;
}

std::string Segment(int marker, std::string_view payload) {
  size_t size = payload.size() + 2;
  return absl::StrCat(Bytes({0xFF, marker, static_cast<int>(size >> 8),
                             static_cast<int>(size & 0xFF)}),
                      payload);
}

std::string Quantizers(int place = 0) {
  return Segment(0xDB, Bytes({place}) + std::string(64, '\2'));
}
// The codes 00, 01 and 10 mean these.
std::string Codes(int place, const std::string &symbols) {
  return Segment(0xC4, Bytes({place, 0, 3}) + std::string(14, '\0') + symbols);
}
std::string FirstCodes() { return Codes(0x00, Bytes({0, 1, 2})); }
// The end of a block, a 1 or its negative, and 16 zeros.
std::string OtherCodes() { return Codes(0x10, Bytes({0, 1, 0xF0})); }
// Grey, 20 by 9 samples.
std::string Frame(int marker = 0xC0) {
  return Segment(marker, Bytes({8, 0, 9, 0, 20, 1, 7, 0x22, 0}));
}
std::string Scan() { return Segment(0xDA, Bytes({1, 7, 0x00, 0, 63, 0})); }
std::string All() {
  return absl::StrCat(Quantizers(), Frame(), FirstCodes(), OtherCodes(),
                      Scan());
}

std::optional<JpegScan> Read(std::string_view headers) {
  return ReadJpegHeaders(bedrock::BlobOf(headers));
}

std::string Written(const std::vector<uint8_t> &bytes) {
  return {bytes.begin(), bytes.end()};
}

TEST(JpegScanTest, HeadersEndWithTheScansOwn) {
  std::string all = All();
  EXPECT_THAT(JpegHeadersSize(bedrock::BlobOf(all)), Optional(all.size()));
  std::string more = all + "scan";
  EXPECT_THAT(JpegHeadersSize(bedrock::BlobOf(more)), Optional(all.size()));
  for (size_t size = 0; size < all.size(); ++size) {
    EXPECT_THAT(JpegHeadersSize(bedrock::BlobOf(all).first(size)),
                Eq(std::nullopt));
  }
  std::string start = Bytes({0xFF, 0xD8}) + all;
  EXPECT_THAT(JpegHeadersSize(bedrock::BlobOf(start)), Eq(std::nullopt));
}

TEST(JpegScanTest, ReadsWhatAScanTakes) {
  ASSERT_OK_AND_ASSIGN(
      JpegScan scan,
      Present(Read(Segment(0xE1, "Exif") + All().substr(0, All().size() - 10) +
                   Segment(0xDD, Bytes({0, 2})) + Scan())));
  EXPECT_THAT(scan.layout.mcus_across, Eq(3U));
  EXPECT_THAT(scan.layout.mcu_rows, Eq(2U));
  ASSERT_THAT(scan.layout.components, SizeIs(1));
  // Of one component alone, blocks are not grouped.
  EXPECT_THAT(scan.layout.BlocksInMcu(), Eq(1U));
  EXPECT_THAT(scan.layout.components[0].quantizers[63], Eq(2));
  EXPECT_THAT(scan.restart_interval, Eq(2U));
}

// T.81 leaves out the code of ones alone, but some programs do not.
TEST(JpegScanTest, ACodeOfOnesIsKnown) {
  std::string codes = Segment(
      0xC4, Bytes({0, 0, 4}) + std::string(14, '\0') + Bytes({0, 1, 2, 3}));
  ASSERT_OK_AND_ASSIGN(JpegScan scan,
                       Present(Read(absl::StrCat(Quantizers(), Frame(), codes,
                                                 OtherCodes(), Scan()))));
  JpegMcuRow row(scan.layout);
  row.blocks[0][0][0] = 5;
  row.blocks[0][1][0] = 5;
  row.blocks[0][2][0] = 5;
  JpegScanState state;
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(WriteJpegRow(scan, 0, row, state, bytes));
  // 11 101 00, 00 00, 00 00.
  EXPECT_THAT(Written(bytes), Eq(Bytes({0b11101000})));
}

TEST(JpegScanTest, RefusesWhatIsNotKnown) {
  ASSERT_TRUE(Read(All()).has_value());
  std::vector<std::string> others = {
      // Something is missing.
      absl::StrCat(Frame(), FirstCodes(), OtherCodes(), Scan()),
      absl::StrCat(Quantizers(), FirstCodes(), OtherCodes(), Scan()),
      absl::StrCat(Quantizers(), Frame(), OtherCodes(), Scan()),
      absl::StrCat(Quantizers(), Frame(), FirstCodes(), Scan()),
      absl::StrCat(Quantizers(1), Frame(), FirstCodes(), OtherCodes(), Scan()),
      // Progressive, lossless, arithmetic codes, and two frames.
      absl::StrCat(Quantizers(), Frame(0xC2), FirstCodes(), OtherCodes(),
                   Scan()),
      absl::StrCat(Quantizers(), Frame(0xC3), FirstCodes(), OtherCodes(),
                   Scan()),
      absl::StrCat(Quantizers(), Frame(0xC9), FirstCodes(), OtherCodes(),
                   Scan()),
      Frame() + All(),
      // Tables that end early, or in no place that there is.
      Segment(0xDB, Bytes({0}) + std::string(63, '\2')) + All(),
      Segment(0xDB, Bytes({0x10}) + std::string(127, '\2')) + All(),
      Quantizers(4) + All(),
      Quantizers(0x20) + All(),
      Segment(0xC4, Bytes({0, 1})) + All(),
      Codes(0, "\1\2") + All(),
      Codes(4, "\1\2\3") + All(),
      Codes(0x20, "\1\2\3") + All(),
      // A symbol twice, a first number of 16 bits, no codes, and too many.
      Codes(0, "\1\2\1") + All(),
      Codes(0, "\1\2\x10") + All(),
      Segment(0xC4, std::string(17, '\0')) + All(),
      Segment(0xC4, Bytes({0, 3}) + std::string(15, '\0') + "\1\2\3") + All(),
      Segment(0xDD, "\1") + All(),
  };
  for (const std::string &frame :
       {// Samples of 12 bits, no lines, no columns, no component, five, one
        // that is not there, and groups and tables that there cannot be.
        Bytes({12, 0, 9, 0, 20, 1, 7, 0x11, 0}),
        Bytes({8, 0, 0, 0, 20, 1, 7, 0x11, 0}),
        Bytes({8, 0, 9, 0, 0, 1, 7, 0x11, 0}), Bytes({8, 0, 9, 0, 20, 0}),
        Bytes({8, 0, 9, 0, 20}),
        Bytes({8, 0, 9, 0, 20, 5}) + std::string(15, '\x11'),
        Bytes({8, 0, 9, 0, 20, 2, 7, 0x11, 0}),
        Bytes({8, 0, 9, 0, 20, 1, 7, 0x01, 0}),
        Bytes({8, 0, 9, 0, 20, 1, 7, 0x10, 0}),
        Bytes({8, 0, 9, 0, 20, 1, 7, 0x51, 0}),
        Bytes({8, 0, 9, 0, 20, 1, 7, 0x15, 0}),
        Bytes({8, 0, 9, 0, 20, 1, 7, 0x11, 4})}) {
    others.push_back(absl::StrCat(Quantizers(), Segment(0xC0, frame),
                                  FirstCodes(), OtherCodes(), Scan()));
  }
  for (const std::string &scan :
       {// Another component, one twice, tables that are not there, and parts
        // of the numbers.
        Bytes({1, 8, 0x00, 0, 63, 0}), Bytes({2, 7, 0, 7, 0, 0, 63, 0}),
        Bytes({1, 7, 0x10, 0, 63, 0}), Bytes({1, 7, 0x01, 0, 63, 0}),
        Bytes({1, 7, 0x40, 0, 63, 0}), Bytes({1, 7, 0x04, 0, 63, 0}),
        Bytes({1, 7, 0x00, 1, 63, 0}), Bytes({1, 7, 0x00, 0, 5, 0}),
        Bytes({1, 7, 0x00, 0, 63, 1}), Bytes({1, 7})}) {
    others.push_back(absl::StrCat(Quantizers(), Frame(), FirstCodes(),
                                  OtherCodes(), Segment(0xDA, scan)));
  }
  // More blocks in an MCU than T.81 has.
  others.push_back(absl::StrCat(
      Quantizers(),
      Segment(0xC0,
              Bytes({8, 0, 9, 0, 20, 3, 7, 0x42, 0, 8, 0x12, 0, 9, 0x11, 0})),
      FirstCodes(), OtherCodes(),
      Segment(0xDA, Bytes({3, 7, 0, 8, 0, 9, 0, 0, 63, 0}))));
  for (size_t i = 0; i < others.size(); ++i) {
    EXPECT_FALSE(Read(others[i]).has_value()) << i;
  }
}

// The bits are worked out by hand.
TEST(JpegScanTest, WritesAScan) {
  ASSERT_OK_AND_ASSIGN(JpegScan scan,
                       Present(Read(absl::StrCat(
                           Quantizers(), Frame(), FirstCodes(), OtherCodes(),
                           Segment(0xDD, Bytes({0, 4})), Scan()))));
  JpegMcuRow row(scan.layout);
  // 3 is 2 bits, 11, and 1 has 16 zeros before it.
  row.blocks[0][0][0] = 3;
  row.blocks[0][0][kJpegZigzag[17]] = 1;
  // 1 less than before, and -1 at the next place.
  row.blocks[0][1][0] = 2;
  row.blocks[0][1][1] = -1;
  // The same, and only zeros.
  row.blocks[0][2][0] = 2;
  JpegScanState state;
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(WriteJpegRow(scan, 0, row, state, bytes));
  // 10 11, 10 01 1 00; 01 0, 01 0 00; 00 00.
  EXPECT_THAT(Written(bytes), Eq(Bytes({0b10111001, 0b10001001})));
  EXPECT_THAT(state.left.bits, Eq(0b0000000U));
  EXPECT_THAT(state.left.count, Eq(7U));
  EXPECT_THAT(state.firsts[0], Eq(2));

  // The second row has a marker behind its first block, and an end.
  for (bool with_ones : {true, false}) {
    JpegScanState after = state;
    after.fills_with_ones = with_ones;
    bytes.clear();
    ASSERT_TRUE(WriteJpegRow(scan, 1, row, after, bytes));
    // The first block is 01 1, 10 01 1 00 now, and the others 10 10, 01 0 00
    // and 00 00.
    int first_end = with_ones ? 0b01111111 : 0;
    int last = with_ones ? 0b00000111 : 0;
    EXPECT_THAT(
        Written(bytes),
        Eq(Bytes({0, 0b11100110, first_end, 0xFF, 0xD0, 0b10100100, last})));
    EXPECT_THAT(after.left.count, Eq(0U));
  }
}

TEST(JpegScanTest, RefusesWhatHasNoCode) {
  ASSERT_OK_AND_ASSIGN(JpegScan scan, Present(Read(All())));
  auto writes = [&](size_t place, int16_t value, uint32_t row_number = 0,
                    JpegBitsLeft left = {}) {
    JpegMcuRow row(scan.layout);
    row.blocks[0][0].at(place) = value;
    JpegScanState state = {.left = left};
    std::vector<uint8_t> bytes;
    return WriteJpegRow(scan, row_number, row, state, bytes);
  };
  EXPECT_TRUE(writes(0, 3));
  EXPECT_FALSE(writes(0, 4));
  EXPECT_FALSE(writes(0, -0x8000));
  EXPECT_TRUE(writes(1, 1));
  EXPECT_FALSE(writes(1, 2));
  EXPECT_FALSE(writes(1, -0x8000));
  // One zero before it.
  EXPECT_FALSE(writes(8, 1));
  // No such row, and no such bits.
  EXPECT_FALSE(writes(0, 3, /*row_number=*/2));
  EXPECT_FALSE(writes(0, 3, 0, {.bits = 0, .count = 8}));
  EXPECT_FALSE(writes(0, 3, 0, {.bits = 2, .count = 1}));
}

}  // namespace
}  // namespace refold
