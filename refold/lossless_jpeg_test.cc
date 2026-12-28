// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That Adobe's own streams come out again is seen in recompress_photo_test.cc.
#include "refold/lossless_jpeg.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAreArray;

constexpr size_t kMost = 1 << 20;

struct Shape {
  uint8_t bits = 16;
  uint8_t rows = 0;
  uint8_t columns = 0;
  uint8_t components = 1;
  uint8_t predictor = 1;
};

// With one table for all, which has a code of 5 bits for each number of bits.
std::vector<uint8_t> HeaderOf(const Shape &shape) {
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 36, 0};
  for (uint8_t bits = 1; bits <= 16; ++bits)
    header.push_back(bits == 5 ? 17 : 0);
  for (uint8_t bits = 0; bits <= 16; ++bits) header.push_back(bits);
  auto size = static_cast<uint8_t>(8 + 3 * shape.components);
  header.insert(header.end(), {0xFF, 0xC3, 0, size, shape.bits, 0, shape.rows,
                               0, shape.columns, shape.components});
  for (uint8_t i = 0; i < shape.components; ++i) {
    header.insert(header.end(), {i, 0x11, 0});
  }
  size = static_cast<uint8_t>(6 + 2 * shape.components);
  header.insert(header.end(), {0xFF, 0xDA, 0, size, shape.components});
  for (uint8_t i = 0; i < shape.components; ++i) {
    header.insert(header.end(), {i, 0});
  }
  header.insert(header.end(), {shape.predictor, 0, 0});
  return header;
}

std::vector<uint16_t> Noise(const Shape &shape) {
  std::mt19937 random(shape.rows);
  std::vector<uint16_t> samples(size_t{shape.rows} * shape.columns *
                                shape.components);
  for (uint16_t &sample : samples) {
    // The least and the most are often there: the longest distances.
    uint32_t most = (1U << shape.bits) - 1;
    uint32_t kind = random() % 4;
    sample = static_cast<uint16_t>(kind == 0   ? 0
                                   : kind == 1 ? most
                                               : random() & most);
  }
  return samples;
}

TEST(LosslessJpegTest, SamplesAndStreamComeBack) {
  const std::vector<uint8_t> kAfter = {0xFF, 0xD9, 0};
  for (uint8_t bits : std::to_array<uint8_t>({8, 12, 14, 16})) {
    for (uint8_t components : std::to_array<uint8_t>({1, 2, 3})) {
      Shape shape = {
          .bits = bits, .rows = 9, .columns = 21, .components = components};
      std::vector<uint16_t> samples = Noise(shape);
      std::vector<uint8_t> header = HeaderOf(shape);
      for (bool with_ones : {false, true}) {
        ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                             WriteLosslessJpeg(header, samples, with_ones));
        size_t end = stream.size();
        stream.insert(stream.end(), kAfter.begin(), kAfter.end());
        ASSERT_OK_AND_ASSIGN(LosslessJpeg read,
                             ReadLosslessJpeg(stream, kMost));
        EXPECT_THAT(read.samples, ElementsAreArray(samples));
        EXPECT_EQ(read.row_samples, size_t{21} * components);
        EXPECT_EQ(read.rows, 9);
        EXPECT_EQ(read.header_size, header.size());
        EXPECT_EQ(read.scan_end, end);
      }
    }
  }
}

// The first sample is foreseen as half of what there is, the first ones of a
// component as those above, and the others as the one before.
TEST(LosslessJpegTest, TheStreamIsAsTheStandardHasIt) {
  Shape shape = {.bits = 8, .rows = 2, .columns = 2, .components = 1};
  std::vector<uint16_t> samples = {129, 131, 127, 127};
  ASSERT_OK_AND_ASSIGN(
      std::vector<uint8_t> stream,
      WriteLosslessJpeg(HeaderOf(shape), samples, /*fills_with_ones=*/true));
  size_t header = HeaderOf(shape).size();
  // 1 is 00001 1, 2 is 00010 10, -2 is 00010 01, and 0 is 00000.
  EXPECT_THAT(
      std::span(stream).subspan(header),
      testing::ElementsAre(0b00001100, 0b01010000, 0b10010000, 0b01111111));
}

// Which T.81 leaves out, but some programs do not.
TEST(LosslessJpegTest, ACodeOfOnlyOnesIsKnown) {
  Shape shape = {.bits = 8, .rows = 2, .columns = 2, .components = 1};
  // 00, 01, 10 and 11 for numbers of 0 to 3 bits.
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 23, 0, 0, 4};
  header.insert(header.end(), 14, 0);
  header.insert(header.end(), {0, 1, 2, 3});
  std::vector<uint8_t> usual = HeaderOf(shape);
  constexpr size_t kUsualTable = 2 + 2 + 36;
  header.insert(header.end(), usual.begin() + kUsualTable, usual.end());
  std::vector<uint16_t> samples = {135, 128, 135, 135};
  ASSERT_OK_AND_ASSIGN(
      std::vector<uint8_t> stream,
      WriteLosslessJpeg(header, samples, /*fills_with_ones=*/true));
  // 7 is 11 111, -7 is 11 000, and 0 is 00.
  EXPECT_THAT(std::span(stream).subspan(header.size()),
              testing::ElementsAre(0b11111110, 0b00000011));
  ASSERT_OK_AND_ASSIGN(LosslessJpeg read, ReadLosslessJpeg(stream, kMost));
  EXPECT_THAT(read.samples, ElementsAreArray(samples));
}

TEST(LosslessJpegTest, OthersAreRefused) {
  Shape shape = {.bits = 12, .rows = 3, .columns = 4, .components = 2};
  std::vector<uint8_t> header = HeaderOf(shape);
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       WriteLosslessJpeg(header, Noise(shape), true));
  auto refuses = [](std::span<const uint8_t> bytes, size_t most) {
    return absl::IsInvalidArgument(ReadLosslessJpeg(bytes, most).status());
  };
  for (size_t size = 0; size < stream.size(); ++size) {
    EXPECT_TRUE(refuses(std::span(stream).first(size), kMost)) << size;
  }
  EXPECT_FALSE(refuses(stream, 24));
  EXPECT_TRUE(refuses(stream, 23));
  shape.predictor = 2;
  EXPECT_THAT(WriteLosslessJpeg(HeaderOf(shape), Noise(shape), true),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Too few samples.
  EXPECT_THAT(WriteLosslessJpeg(header, std::vector<uint16_t>(23), true),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(LosslessJpegTest, WhateverIsReadIsWrittenAgain) {
  Shape shape = {.bits = 12, .rows = 3, .columns = 4, .components = 2};
  ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> stream,
                       WriteLosslessJpeg(HeaderOf(shape), Noise(shape), true));
  for (size_t i = 0; i < 8 * stream.size(); ++i) {
    std::vector<uint8_t> damaged = stream;
    damaged[i / 8] ^= static_cast<uint8_t>(1U << (i % 8));
    absl::StatusOr<LosslessJpeg> read = ReadLosslessJpeg(damaged, kMost);
    if (!read.ok()) {
      EXPECT_THAT(read, StatusIs(absl::StatusCode::kInvalidArgument));
      continue;
    }
    ASSERT_OK_AND_ASSIGN(
        std::vector<uint8_t> again,
        WriteLosslessJpeg(std::span(damaged).first(read->header_size),
                          read->samples, read->fills_with_ones));
    EXPECT_THAT(again,
                ElementsAreArray(std::span(damaged).first(read->scan_end)));
  }
}

}  // namespace
}  // namespace refold
