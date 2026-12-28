// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lossless_tiles.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/lossless_jpeg.h"
#include "refold/testonly/fake_photo.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr size_t kStride = 40;
constexpr size_t kAllRows = 20;
// Two rows of two tiles, which go past the picture on two sides.
constexpr TiledPicture kPicture = {.stride = kStride,
                                   .left = 4,
                                   .top = 2,
                                   .width = 30,
                                   .rows = 14,
                                   .tile_width = 16,
                                   .tile_rows = 8};

std::vector<uint16_t> Samples() {
  return MakeSensorPicture({.width = kStride, .rows = kAllRows});
}

// Of 8 rows of 8 samples of two components.
std::vector<uint8_t> Header() {
  std::vector<uint8_t> header = {0xFF, 0xD8, 0xFF, 0xC4, 0, 36, 0};
  for (int bits = 1; bits <= 16; ++bits) header.push_back(bits == 5 ? 17 : 0);
  for (uint8_t bits = 0; bits <= 16; ++bits) header.push_back(bits);
  header.insert(header.end(),
                {0xFF, 0xC3, 0,    14,   16, 0,  8, 0, 8, 2, 0, 0x11, 0, 1,
                 0x11, 0,    0xFF, 0xDA, 0,  10, 2, 0, 0, 1, 0, 1,    0, 0});
  return header;
}

// What lies past the picture is `past`, or repeats its last two of each.
struct Tiles {
  bool repeats = false;
  uint16_t past = 0;
};

absl::StatusOr<std::vector<std::vector<uint8_t>>> RowOfTiles(size_t row,
                                                             Tiles tiles) {
  std::vector<uint16_t> samples = Samples();
  std::vector<std::vector<uint8_t>> made;
  for (size_t across = 0; across < 2; ++across) {
    std::vector<uint16_t> tile;
    for (size_t y = row * 8; y < row * 8 + 8; ++y) {
      for (size_t x = across * 16; x < across * 16 + 16; ++x) {
        size_t from_x = x < 30 ? x : 28 + x % 2;
        size_t from_y = y < 14 ? y : 12 + y % 2;
        bool is_past = x >= 30 || y >= 14;
        tile.push_back(is_past && !tiles.repeats
                           ? tiles.past
                           : samples[(from_y + 2) * kStride + from_x + 4]);
      }
    }
    ASSIGN_OR_RETURN(made.emplace_back(),
                     WriteLosslessJpeg(Header(), tile, across == 0));
    made.back().insert(made.back().end(), {0xFF, 0xD9});
  }
  return made;
}

struct Written {
  std::string tiles;
  std::string record;
  TileCounts counts;
};

absl::StatusOr<Written> Write(Tiles tiles) {
  Written written;
  std::unique_ptr<const Bytes> samples = InMemory(SensorBytes(Samples()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  LosslessTilesWriter writer(kPicture, *samples, file);
  for (size_t row = 0; row < 2; ++row) {
    ASSIGN_OR_RETURN(std::vector<std::vector<uint8_t>> made,
                     RowOfTiles(row, tiles));
    for (const std::vector<uint8_t> &tile : made) {
      written.tiles.append(tile.begin(), tile.end());
    }
    RETURN_IF_ERROR(writer.AddRow(made));
  }
  ASSIGN_OR_RETURN(written.counts, writer.Finish());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  ASSIGN_OR_RETURN(written.record, ReadAll(*bytes));
  return written;
}

absl::StatusOr<std::string> Rebuild(std::string_view record) {
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> tiles,
      OpenOwning(LosslessTilesFunction(), "",
                 Own(InMemory(SensorBytes(Samples())), InMemory(record))));
  return ReadAll(*tiles);
}

TEST(LosslessTilesTest, TilesComeBackWhateverLiesPastThePicture) {
  for (Tiles tiles : {Tiles{.repeats = false}, Tiles{.repeats = true}}) {
    ASSERT_OK_AND_ASSIGN(Written written, Write(tiles));
    EXPECT_EQ(written.counts.made, 4);
    EXPECT_EQ(written.counts.kept, 0);
    EXPECT_THAT(Rebuild(written.record), IsOkAndHolds(written.tiles));
  }
  // Only the first tile has nothing past the picture.
  ASSERT_OK_AND_ASSIGN(Written written, Write({.past = 7}));
  EXPECT_EQ(written.counts.made, 1);
  EXPECT_EQ(written.counts.kept, 3);
  EXPECT_THAT(Rebuild(written.record), IsOkAndHolds(written.tiles));
}

TEST(LosslessTilesTest, DamageIsAnErrorAndNeverOtherBytes) {
  ASSERT_OK_AND_ASSIGN(Written written, Write({.past = 7}));
  for (size_t i = 0; i < 8 * written.record.size(); ++i) {
    std::string damaged = written.record;
    damaged[i / 8] ^= static_cast<char>(1U << (i % 8));
    absl::StatusOr<std::string> rebuilt = Rebuild(damaged);
    if (rebuilt.ok()) {
      EXPECT_EQ(*rebuilt, written.tiles) << i;
    } else {
      EXPECT_THAT(rebuilt, StatusIs(absl::StatusCode::kDataLoss)) << i;
    }
  }
}

// A record that says of itself that it is whole.
absl::StatusOr<std::string> RecordWith(const TiledPicture &picture,
                                       std::string_view chunk, uint64_t offset,
                                       size_t chunks) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter table(file);
  for (size_t i = 0; i < chunks; ++i) {
    RETURN_IF_ERROR(table.Add(offset + i * 8 * kStride * 2,
                              (i == 0 ? 8 : 6) * kStride * 2,
                              bedrock::BlobOf("none"), chunk));
  }
  std::string file_record;
  for (uint64_t number :
       {picture.stride, picture.left, picture.top, picture.width, picture.rows,
        picture.tile_width, picture.tile_rows}) {
    AppendShortNumber(file_record, number);
  }
  RETURN_IF_ERROR(table.Finish(file_record).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

TEST(LosslessTilesTest, RecordsThatNobodyWritesAreRefused) {
  constexpr uint64_t kFirst = 2 * kStride * 2;
  // Two tiles that are kept: "no" and "ne".
  const std::string kKept("\0\2no\0\2ne", 8);
  ASSERT_OK_AND_ASSIGN(std::string good,
                       RecordWith(kPicture, kKept, kFirst, 2));
  EXPECT_THAT(Rebuild(good), IsOkAndHolds("nonenone"));

  struct Case {
    std::string_view what;
    TiledPicture picture = kPicture;
    std::string chunk;
    uint64_t offset = kFirst;
    size_t chunks = 2;
  };
  TiledPicture wide = kPicture;
  wide.width = kStride;
  for (const Case &one : std::vector<Case>{
           {.what = "no such picture", .picture = wide, .chunk = kKept},
           {.what = "beside its band", .chunk = kKept, .offset = kFirst + 2},
           {.what = "too few rows", .chunk = kKept, .chunks = 1},
           {.what = "no such kind", .chunk = std::string("\3\2no\0\2ne", 8)},
           {.what = "no header", .chunk = std::string("\1\2no\0\0\2ne", 9)},
           {.what = "one tile", .chunk = kKept.substr(0, 4)},
           {.what = "more than the tiles", .chunk = kKept + "x"},
           {.what = "nothing", .chunk = ""},
       }) {
    ASSERT_OK_AND_ASSIGN(
        std::string record,
        RecordWith(one.picture, one.chunk, one.offset, one.chunks));
    EXPECT_THAT(Rebuild(record), StatusIs(absl::StatusCode::kDataLoss))
        << one.what;
  }

  ASSERT_OK_AND_ASSIGN(
      std::string no_header,
      RecordWith(kPicture, std::string("\1\2no\0\0\2ne", 9), kFirst, 2));
  EXPECT_THAT(Rebuild(no_header),
              StatusIs(absl::StatusCode::kDataLoss,
                       ::testing::HasSubstr("not a lossless JPEG")));
}

TEST(LosslessTilesTest, OtherInputsAreRefused) {
  ASSERT_OK_AND_ASSIGN(Written written, Write({}));
  std::unique_ptr<const Bytes> samples = InMemory(SensorBytes(Samples()));
  std::unique_ptr<const Bytes> record = InMemory(written.record);
  std::unique_ptr<const Function> function = LosslessTilesFunction();
  EXPECT_THAT(OpenOwning(*function, "x", Own(View(*samples), View(*record))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, "", Own(View(*record))),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(LosslessTilesTest, PicturesAreSoundIfTheyFitInTheirRowsAndInMemory) {
  EXPECT_TRUE(kPicture.IsSound());
  EXPECT_FALSE(TiledPicture{}.IsSound());
  auto is_sound = [](auto change) {
    TiledPicture picture = kPicture;
    change(picture);
    return picture.IsSound();
  };
  using Picture = TiledPicture;
  EXPECT_TRUE(is_sound([](Picture &one) { one.left = 10; }));
  EXPECT_FALSE(is_sound([](Picture &one) { one.left = 11; }));
  EXPECT_FALSE(is_sound([](Picture &one) { one.left = ~uint64_t{0}; }));
  EXPECT_FALSE(is_sound([](Picture &one) { one.top = ~uint64_t{0}; }));
  EXPECT_FALSE(is_sound([](Picture &one) { one.rows = 0; }));
  EXPECT_FALSE(is_sound([](Picture &one) { one.tile_width = 0; }));
  EXPECT_FALSE(
      is_sound([](Picture &one) { one.tile_rows = uint64_t{1} << 60; }));
  // A row of tiles of 2^25 samples, and one of more.
  auto set_size = [](uint64_t tile_rows) {
    return [tile_rows](Picture &one) {
      one.stride = 1 << 15;
      one.tile_rows = tile_rows;
    };
  };
  EXPECT_TRUE(is_sound(set_size(1 << 10)));
  EXPECT_FALSE(is_sound(set_size((1 << 10) + 1)));
}

}  // namespace
}  // namespace refold
