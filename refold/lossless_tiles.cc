// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lossless_tiles.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/lossless_jpeg.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

constexpr uint64_t kSampleBytes = 2;
// A TIFF may say more, but no camera has it.
constexpr uint64_t kMostSide = 1 << 17;
// Of a row of tiles.
constexpr uint64_t kMostRowSamples = 1 << 25;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of lossless JPEG tiles");
}

// What a tile's place in the record begins with. Stored data depends on the
// numbers.
enum class TileKind : uint8_t {
  kKept = 0,
  // What of a tile lies past the picture is 0, or repeats the picture's last
  // two columns and rows, which have all four colours.
  kZerosAfter = 1,
  kRepeats = 2,
};
// Added to a kind that is made: ones fill the last byte of the scan.
constexpr uint8_t kFilledWithOnes = 4;

// The samples of the rows that a row of tiles needs.
class Band {
 public:
  Band(const TiledPicture &picture, std::span<const uint8_t> bytes)
      : picture_(picture),
        bytes_(bytes),
        rows_(bytes.size() / kSampleBytes / picture.stride) {}

  std::vector<uint16_t> TileOf(uint64_t across, TileKind kind) const {
    std::vector<uint16_t> tile;
    tile.reserve(picture_.tile_width * picture_.tile_rows);
    uint64_t first = across * picture_.tile_width;
    for (uint64_t y = 0; y < picture_.tile_rows; ++y) {
      for (uint64_t x = first; x < first + picture_.tile_width; ++x) {
        bool is_past = x >= picture_.width || y >= rows_;
        tile.push_back(is_past && kind == TileKind::kZerosAfter
                           ? uint16_t{0}
                           : At(Within(x, picture_.width), Within(y, rows_)));
      }
    }
    return tile;
  }

 private:
  // The last place of the same colour, if this one is past the end.
  static uint64_t Within(uint64_t place, uint64_t size) {
    if (place < size) return place;
    return size < 2 ? 0 : size - 2 + (place - size) % 2;
  }
  uint16_t At(uint64_t x, uint64_t y) const {
    size_t at = (y * picture_.stride + picture_.left + x) * kSampleBytes;
    return static_cast<uint16_t>(bytes_[at] | bytes_[at + 1] << 8);
  }

  const TiledPicture &picture_;
  std::span<const uint8_t> bytes_;
  uint64_t rows_;
};

struct BandPlace {
  uint64_t offset = 0;
  uint64_t size = 0;
};
BandPlace PlaceOfBand(const TiledPicture &picture, uint64_t row) {
  uint64_t first = row * picture.tile_rows;
  uint64_t rows = std::min(picture.tile_rows, picture.rows - first);
  uint64_t row_bytes = picture.stride * kSampleBytes;
  return {.offset = (picture.top + first) * row_bytes,
          .size = rows * row_bytes};
}

void AppendBytes(std::string &out, std::span<const uint8_t> bytes) {
  AppendShortNumber(out, bytes.size());
  out.append(bytes.begin(), bytes.end());
}

// The record of a tile, or "" if it does not come out of the samples.
std::string RecordOfTile(const TiledPicture &picture, const Band &band,
                         uint64_t across, std::span<const uint8_t> bytes) {
  absl::StatusOr<LosslessJpeg> jpeg =
      ReadLosslessJpeg(bytes, picture.tile_width * picture.tile_rows);
  if (!jpeg.ok() || jpeg->row_samples != picture.tile_width ||
      jpeg->rows != picture.tile_rows) {
    return "";
  }
  for (TileKind kind : {TileKind::kZerosAfter, TileKind::kRepeats}) {
    if (band.TileOf(across, kind) != jpeg->samples) continue;
    // ReadLosslessJpeg saw that these samples give the stream.
    std::string record(
        1, static_cast<char>(static_cast<uint8_t>(kind) |
                             (jpeg->fills_with_ones ? kFilledWithOnes : 0)));
    AppendBytes(record, bytes.first(jpeg->header_size));
    AppendBytes(record, bytes.subspan(jpeg->scan_end));
    return record;
  }
  return "";
}

class TilesRebuilder : public ChunkRebuilder {
 public:
  TilesRebuilder(std::shared_ptr<const ChunkTable> table,
                 const TiledPicture &picture)
      : table_(std::move(table)), picture_(picture) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    const Chunk &chunk = table_->chunks()[index];
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
    std::vector<uint8_t> samples(chunk.contents_size);
    RETURN_IF_ERROR(table_->contents().ReadAt(chunk.contents_offset, samples));
    Band band(picture_, samples);
    Decoder decoder = {.left = record};
    std::vector<uint8_t> tiles;
    for (uint64_t across = 0; across < picture_.tiles_across(); ++across) {
      std::string_view kind_byte = decoder.Bytes(1);
      if (!decoder.ok) return Damaged();
      auto kind = static_cast<uint8_t>(kind_byte[0]);
      std::span<const uint8_t> first =
          bedrock::BlobOf(decoder.Bytes(decoder.ShortNumber()));
      if (!decoder.ok) return Damaged();
      if (kind == static_cast<uint8_t>(TileKind::kKept)) {
        tiles.insert(tiles.end(), first.begin(), first.end());
        continue;
      }
      auto padding = static_cast<TileKind>(kind & ~kFilledWithOnes);
      if (padding != TileKind::kZerosAfter && padding != TileKind::kRepeats) {
        return Damaged();
      }
      std::span<const uint8_t> after =
          bedrock::BlobOf(decoder.Bytes(decoder.ShortNumber()));
      if (!decoder.ok) return Damaged();
      absl::StatusOr<std::vector<uint8_t>> tile = WriteLosslessJpeg(
          first, band.TileOf(across, padding), (kind & kFilledWithOnes) != 0);
      if (!tile.ok()) return Damaged();
      tiles.insert(tiles.end(), tile->begin(), tile->end());
      tiles.insert(tiles.end(), after.begin(), after.end());
    }
    if (!decoder.left.empty()) return Damaged();
    return tiles;
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
  const TiledPicture picture_;
};

class TilesMaker : public Function {
 public:
  std::string_view name() const override { return "lossless-tiles"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(
        std::shared_ptr<const ChunkTable> table,
        ChunkTable::Open(std::move(inputs[0]), std::move(inputs[1])));
    Decoder decoder = {.left = table->file_record()};
    TiledPicture picture;
    for (uint64_t *number :
         {&picture.stride, &picture.left, &picture.top, &picture.width,
          &picture.rows, &picture.tile_width, &picture.tile_rows}) {
      *number = decoder.ShortNumber();
    }
    if (!decoder.ok || !decoder.left.empty() || !picture.IsSound() ||
        table->chunks().size() != picture.tiles_down()) {
      return Damaged();
    }
    for (uint64_t row = 0; row < picture.tiles_down(); ++row) {
      const Chunk &chunk = table->chunks()[row];
      BandPlace place = PlaceOfBand(picture, row);
      if (chunk.contents_offset != place.offset ||
          chunk.contents_size != place.size) {
        return Damaged();
      }
    }
    return RebuiltChunks(
        table, std::make_unique<TilesRebuilder>(table, picture), kept_);
  }

 private:
  // Some rows of tiles of a large picture.
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{32} << 20);
};

}  // namespace

bool TiledPicture::IsSound() const {
  for (uint64_t side : {stride, width, rows, tile_width, tile_rows}) {
    if (side == 0 || side > kMostSide) return false;
  }
  return left <= stride && width <= stride - left && top <= kMostSide &&
         tile_rows * std::max(stride, width + tile_width) <= kMostRowSamples;
}
uint64_t TiledPicture::tiles_across() const {
  return (width + tile_width - 1) / tile_width;
}
uint64_t TiledPicture::tiles_down() const {
  return (rows + tile_rows - 1) / tile_rows;
}

absl::Status LosslessTilesWriter::AddRow(
    std::span<const std::vector<uint8_t>> tiles) {
  BandPlace place = PlaceOfBand(picture_, row_);
  std::vector<uint8_t> samples(place.size);
  RETURN_IF_ERROR(samples_.ReadAt(place.offset, samples));
  Band band(picture_, samples);
  std::string record;
  std::vector<uint8_t> packed;
  for (size_t across = 0; across < tiles.size(); ++across) {
    const std::vector<uint8_t> &tile = tiles[across];
    std::string made = RecordOfTile(picture_, band, across, tile);
    if (made.empty()) {
      ++counts_.kept;
      record.push_back(static_cast<char>(TileKind::kKept));
      AppendBytes(record, tile);
    } else {
      ++counts_.made;
      record += made;
    }
    packed.insert(packed.end(), tile.begin(), tile.end());
  }
  ++row_;
  return table_.Add(place.offset, place.size, packed, record);
}

absl::StatusOr<TileCounts> LosslessTilesWriter::Finish() {
  std::string file_record;
  for (uint64_t number :
       {picture_.stride, picture_.left, picture_.top, picture_.width,
        picture_.rows, picture_.tile_width, picture_.tile_rows}) {
    AppendShortNumber(file_record, number);
  }
  RETURN_IF_ERROR(table_.Finish(file_record).status());
  return counts_;
}

std::shared_ptr<const Function> LosslessTilesFunction() {
  return std::make_shared<TilesMaker>();
}

}  // namespace refold
