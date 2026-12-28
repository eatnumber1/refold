// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_model.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_quick_model.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Lt;
using ::testing::SizeIs;

constexpr uint32_t kTableBits = 12;

struct Picture {
  JpegLayout layout;
  std::vector<JpegMcuRow> rows;
};

JpegComponent Component(uint32_t across, uint32_t down, uint16_t quantizer) {
  JpegComponent component = {.across = across, .down = down};
  component.quantizers.fill(quantizer);
  return component;
}

// Its numbers are up to `most`, or its negative, and get smaller after the
// first of each block. Many are 0.
Picture RandomPicture(std::vector<JpegComponent> components, int32_t most,
                      uint32_t seed) {
  Picture picture;
  picture.layout = {
      .mcus_across = 5, .mcu_rows = 3, .components = std::move(components)};
  std::mt19937 random(seed);
  for (uint32_t i = 0; i < picture.layout.mcu_rows; ++i) {
    JpegMcuRow &row = picture.rows.emplace_back(picture.layout);
    for (std::vector<JpegBlock> &blocks : row.blocks) {
      for (JpegBlock &block : blocks) {
        size_t count = random() % 65;
        for (size_t z = 0; z < count; ++z) {
          int32_t limit = 1 + most / static_cast<int32_t>(1 + z * z / 8);
          auto size = static_cast<int32_t>(
              random() % static_cast<uint32_t>(limit < most ? limit : most));
          if (random() % 64 == 0) size = most;
          block.at(kJpegZigzag.at(z)) =
              static_cast<int16_t>(random() % 2 == 0 ? size : -size);
        }
      }
    }
  }
  return picture;
}

template <class Model>
std::vector<uint8_t> Write(const Picture &picture) {
  Model model(picture.layout, kTableBits);
  for (JpegMcuRow row : picture.rows) model.Code(row);
  return model.Finish();
}

template <class Model>
std::vector<std::vector<std::vector<JpegBlock>>> Read(
    const JpegLayout &layout, std::span<const uint8_t> bytes) {
  Model model(layout, kTableBits, bytes);
  std::vector<std::vector<std::vector<JpegBlock>>> rows;
  JpegMcuRow row(layout);
  for (uint32_t i = 0; i < layout.mcu_rows; ++i) {
    model.Code(row);
    rows.push_back(row.blocks);
  }
  return rows;
}

std::vector<std::vector<std::vector<JpegBlock>>> BlocksOf(
    const Picture &picture) {
  std::vector<std::vector<std::vector<JpegBlock>>> rows;
  for (const JpegMcuRow &row : picture.rows) rows.push_back(row.blocks);
  return rows;
}

// Every way to group blocks that T.81 has a name for, and some that no program
// writes.
std::vector<std::vector<JpegComponent>> AnyComponents(uint16_t quantizer) {
  auto of = [&](uint32_t across, uint32_t down) {
    return Component(across, down, quantizer);
  };
  return {
      {of(1, 1)},
      {of(1, 1), of(1, 1), of(1, 1)},
      {of(2, 1), of(1, 1), of(1, 1)},
      {of(1, 2), of(1, 1), of(1, 1)},
      {of(2, 2), of(1, 1), of(1, 1)},
      {of(4, 1), of(1, 1), of(1, 1)},
      {of(2, 2), of(2, 1), of(1, 2)},
      {of(1, 1), of(2, 2), of(1, 1)},
      {of(1, 1), of(2, 2), of(2, 2)},
      {of(3, 2), of(2, 1), of(1, 2)},
      {of(2, 2), of(1, 1), of(1, 1), of(2, 2)},
      {of(1, 1), of(3, 1), of(1, 4), of(1, 2)},
      {of(1, 1), of(1, 1)},
  };
}

// The models with each kind of floating point. What the quick one makes of a
// number is proved to come back (refold/core/proof/jpeg_quick_number_proof.cc).
// That whole pictures do is tested, as a proof of a single bit through
// JpegQuickCoder stopped where that allocates its megabytes of memory, for
// which crux has no operator new.
struct Best {
  using Exact = JpegModel<ExactFloat>;
  using Soft = JpegModel<SoftFloat>;
};
struct Quick {
  using Exact = JpegQuickModel<ExactFloat>;
  using Soft = JpegQuickModel<SoftFloat>;
};
template <class Model>
class JpegModelTest : public testing::Test {};
using Models = testing::Types<Best, Quick>;
TYPED_TEST_SUITE(JpegModelTest, Models);

TYPED_TEST(JpegModelTest, AnyNumbersComeBack) {
  uint32_t seed = 0;
  // As a table may have them. 0 is in no table that makes sense.
  for (int quantizer : {0, 1, 20, 255, 0xFFFF}) {
    for (int32_t most : {1, 30, kJpegLimit - 1}) {
      for (const std::vector<JpegComponent> &components :
           AnyComponents(static_cast<uint16_t>(quantizer))) {
        SCOPED_TRACE(++seed);
        Picture picture = RandomPicture(components, most, seed);
        std::vector<uint8_t> bytes = Write<typename TypeParam::Exact>(picture);
        ASSERT_TRUE(Read<typename TypeParam::Exact>(picture.layout, bytes) ==
                    BlocksOf(picture));
      }
    }
  }
}

// Also where numbers are as large as they can be, so that nothing in between
// is no number, whose bits may differ.
TYPED_TEST(JpegModelTest, IntegersAloneMakeTheSame) {
  uint32_t seed = 0;
  for (int number : {1, 0xFFFF}) {
    auto quantizer = static_cast<uint16_t>(number);
    for (int32_t most : {30, kJpegLimit - 1}) {
      SCOPED_TRACE(++seed);
      Picture picture =
          RandomPicture({Component(2, 1, quantizer), Component(1, 1, quantizer),
                         Component(1, 1, 1)},
                        most, seed);
      std::vector<uint8_t> bytes = Write<typename TypeParam::Exact>(picture);
      EXPECT_THAT(Write<typename TypeParam::Soft>(picture), Eq(bytes));
      EXPECT_TRUE(Read<typename TypeParam::Soft>(picture.layout, bytes) ==
                  BlocksOf(picture));
    }
  }
}

TYPED_TEST(JpegModelTest, DamagedBytesGiveNumbersInTheirLimits) {
  std::mt19937 random(1);
  for (const std::vector<JpegComponent> &components : AnyComponents(3)) {
    std::vector<uint8_t> bytes(random() % 5000);
    for (uint8_t &byte : bytes) byte = static_cast<uint8_t>(random());
    JpegLayout layout = {
        .mcus_across = 7, .mcu_rows = 2, .components = components};
    for (const auto &row : Read<typename TypeParam::Exact>(layout, bytes)) {
      for (const std::vector<JpegBlock> &blocks : row) {
        for (const JpegBlock &block : blocks) {
          for (int16_t value : block) {
            ASSERT_THAT(std::abs(value), Lt(kJpegLimit));
          }
        }
      }
    }
  }
}

// What a smooth picture has: each block is as the one before it, and nearly
// all that is written is that.
TYPED_TEST(JpegModelTest, WhatIsForeseenTakesLittle) {
  Picture picture;
  picture.layout = {
      .mcus_across = 64, .mcu_rows = 16, .components = {Component(1, 1, 8)}};
  for (uint32_t i = 0; i < picture.layout.mcu_rows; ++i) {
    JpegMcuRow &row = picture.rows.emplace_back(picture.layout);
    for (JpegBlock &block : row.blocks[0]) {
      block[0] = 200;
      block[8] = -7;
    }
  }
  // 1,024 blocks.
  EXPECT_THAT(Write<typename TypeParam::Exact>(picture), SizeIs(Lt(150U)));
}

}  // namespace
}  // namespace refold
