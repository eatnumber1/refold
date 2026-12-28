// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/raw_photo_plan.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/deflate_pack.h"
#include "refold/dng_original.h"
#include "refold/file_bytes.h"
#include "refold/lossless_jpeg.h"
#include "refold/lossless_tiles.h"
#include "refold/lytro.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/sensor_pack.h"
#include "refold/tiff.h"

namespace refold {
namespace {

constexpr uint64_t kSampleBytes = 2;
// More strips or tiles than any camera writes.
constexpr uint64_t kMostPieces = 1 << 16;
// Between two tiles, as where each begins at an even place.
constexpr uint64_t kMostGap = 64;
// A picture in tiles is held in memory, and the one of the original beside it.
constexpr uint64_t kMostSamples = uint64_t{1} << 27;
// Of a tile, for each sample, and for its header. Samples that are no noise
// take less than the 2 that they have without compression. What a file says to
// be a tile is held in memory, also whenever it is read.
constexpr uint64_t kMostSampleBytes = 4;
constexpr uint64_t kMostHeaderBytes = 4096;
// By how many samples a DNG's picture may be less at an edge than the one of
// the file inside. Each more takes a look at another place.
constexpr uint64_t kMostEdge = 512;

struct Stretch {
  uint64_t offset = 0;
  uint64_t size = 0;
};

// Empty if there is no field, or it has no numbers.
absl::StatusOr<std::vector<uint64_t>> NumbersOf(const Bytes &file,
                                                const Tiff &tiff,
                                                const TiffDirectory &directory,
                                                uint16_t tag) {
  const TiffField *field = directory.Find(tag);
  if (field == nullptr) return std::vector<uint64_t>();
  absl::StatusOr<std::vector<uint64_t>> numbers =
      TiffNumbers(file, tiff, *field, kMostPieces);
  if (absl::IsInvalidArgument(numbers.status())) return std::vector<uint64_t>();
  return numbers;
}

// `otherwise` if there is no field, or it has other than one number.
absl::StatusOr<uint64_t> NumberOf(const Bytes &file, const Tiff &tiff,
                                  const TiffDirectory &directory, uint16_t tag,
                                  uint64_t otherwise) {
  ASSIGN_OR_RETURN(std::vector<uint64_t> numbers,
                   NumbersOf(file, tiff, directory, tag));
  return numbers.size() == 1 ? numbers[0] : otherwise;
}

// The samples of a sensor, one after another without compression. Each has 2
// bytes, but in Lytro's files (refold/lytro.h).
struct PlainPicture {
  uint64_t width = 0;
  uint64_t rows = 0;
  Stretch place;
};

// The samples of a sensor in tiles of lossless JPEG.
struct TilesOfPicture {
  uint64_t width = 0;
  uint64_t rows = 0;
  uint64_t tile_width = 0;
  uint64_t tile_rows = 0;
  // Each with what lies between it and the next one.
  std::vector<Stretch> tiles;
  // All of them.
  Stretch place;
};

// Whether the directory is of a sensor's picture with this compression.
absl::StatusOr<bool> HasPicture(const Bytes &file, const Tiff &tiff,
                                const TiffDirectory &directory,
                                uint64_t compression) {
  ASSIGN_OR_RETURN(uint64_t photometric,
                   NumberOf(file, tiff, directory, kTiffPhotometric, 0));
  ASSIGN_OR_RETURN(uint64_t its_compression,
                   NumberOf(file, tiff, directory, kTiffCompression, 0));
  ASSIGN_OR_RETURN(uint64_t samples_per_pixel,
                   NumberOf(file, tiff, directory, kTiffSamplesPerPixel, 1));
  return photometric == kTiffMosaic && its_compression == compression &&
         samples_per_pixel == 1;
}

absl::StatusOr<std::optional<PlainPicture>> PlainPictureOf(
    const Bytes &file, const Tiff &tiff, const TiffDirectory &directory) {
  ASSIGN_OR_RETURN(bool has_picture,
                   HasPicture(file, tiff, directory, kTiffUncompressed));
  if (!has_picture || tiff.is_big_endian) return std::nullopt;
  ASSIGN_OR_RETURN(uint64_t width,
                   NumberOf(file, tiff, directory, kTiffWidth, 0));
  ASSIGN_OR_RETURN(uint64_t rows,
                   NumberOf(file, tiff, directory, kTiffRows, 0));
  ASSIGN_OR_RETURN(std::vector<uint64_t> offsets,
                   NumbersOf(file, tiff, directory, kTiffStripOffsets));
  ASSIGN_OR_RETURN(std::vector<uint64_t> sizes,
                   NumbersOf(file, tiff, directory, kTiffStripSizes));
  if (width == 0 || rows == 0 || offsets.empty() ||
      offsets.size() != sizes.size()) {
    return std::nullopt;
  }
  PlainPicture picture = {
      .width = width, .rows = rows, .place = {.offset = offsets[0]}};
  for (size_t i = 0; i < offsets.size(); ++i) {
    if (offsets[i] != picture.place.offset + picture.place.size) {
      return std::nullopt;
    }
    picture.place.size += sizes[i];
  }
  // This is how it is seen that samples have 2 bytes: the field for their bits
  // says 12 or 14 of them. None of the numbers has more than 32 bits.
  if (picture.place.size % rows != 0 ||
      picture.place.size / rows != width * kSampleBytes ||
      !InRange(file.size(), picture.place.offset, picture.place.size)) {
    return std::nullopt;
  }
  return picture;
}

absl::StatusOr<std::optional<TilesOfPicture>> TilesOf(
    const Bytes &file, const Tiff &tiff, const TiffDirectory &directory) {
  ASSIGN_OR_RETURN(bool has_picture,
                   HasPicture(file, tiff, directory, kTiffJpeg));
  if (!has_picture) return std::nullopt;
  TilesOfPicture picture;
  for (auto [tag, number] : {std::pair(kTiffWidth, &picture.width),
                             std::pair(kTiffRows, &picture.rows),
                             std::pair(kTiffTileWidth, &picture.tile_width),
                             std::pair(kTiffTileRows, &picture.tile_rows)}) {
    ASSIGN_OR_RETURN(*number, NumberOf(file, tiff, directory, tag, 0));
  }
  ASSIGN_OR_RETURN(std::vector<uint64_t> offsets,
                   NumbersOf(file, tiff, directory, kTiffTileOffsets));
  ASSIGN_OR_RETURN(std::vector<uint64_t> sizes,
                   NumbersOf(file, tiff, directory, kTiffTileSizes));
  TiledPicture layout = {.stride = picture.width,
                         .width = picture.width,
                         .rows = picture.rows,
                         .tile_width = picture.tile_width,
                         .tile_rows = picture.tile_rows};
  if (!layout.IsSound() || picture.width * picture.rows > kMostSamples ||
      offsets.size() != layout.tiles_across() * layout.tiles_down() ||
      sizes.size() != offsets.size()) {
    return std::nullopt;
  }
  uint64_t most_size =
      picture.tile_width * picture.tile_rows * kMostSampleBytes +
      kMostHeaderBytes;
  for (size_t i = 0; i < offsets.size(); ++i) {
    uint64_t end = offsets[i] + sizes[i];
    if (sizes[i] == 0 || sizes[i] > most_size || end > file.size()) {
      return std::nullopt;
    }
    if (i + 1 < offsets.size()) {
      uint64_t next = offsets[i + 1];
      if (next < end || next - end > kMostGap) return std::nullopt;
      end = next;
    }
    picture.tiles.push_back({.offset = offsets[i], .size = end - offsets[i]});
  }
  picture.place = {.offset = offsets[0],
                   .size = offsets.back() + sizes.back() - offsets[0]};
  return picture;
}

absl::StatusOr<std::vector<uint8_t>> ReadStretch(const Bytes &file,
                                                 const Stretch &stretch) {
  std::vector<uint8_t> bytes(stretch.size);
  RETURN_IF_ERROR(file.ReadAt(stretch.offset, bytes));
  return bytes;
}

// The samples of the picture, each as 2 bytes with the lower one first. Those
// of a tile that is no lossless JPEG are 0. nullopt if that is most of them.
absl::StatusOr<std::optional<std::vector<uint8_t>>> DecodeTiles(
    const Bytes &file, const TilesOfPicture &picture) {
  std::vector<uint8_t> samples(picture.width * picture.rows * kSampleBytes);
  size_t across = (picture.width + picture.tile_width - 1) / picture.tile_width;
  size_t others = 0;
  for (size_t i = 0; i < picture.tiles.size(); ++i) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadStretch(file, picture.tiles[i]));
    absl::StatusOr<LosslessJpeg> jpeg =
        ReadLosslessJpeg(bytes, picture.tile_width * picture.tile_rows);
    if (!jpeg.ok() || jpeg->row_samples != picture.tile_width ||
        jpeg->rows != picture.tile_rows) {
      if (++others > picture.tiles.size() / 2) return std::nullopt;
      continue;
    }
    uint64_t left = i % across * picture.tile_width;
    uint64_t top = i / across * picture.tile_rows;
    uint64_t width = std::min(picture.tile_width, picture.width - left);
    uint64_t rows = std::min(picture.tile_rows, picture.rows - top);
    for (uint64_t y = 0; y < rows; ++y) {
      size_t to = ((top + y) * picture.width + left) * kSampleBytes;
      for (uint64_t x = 0; x < width; ++x, to += kSampleBytes) {
        uint16_t sample = jpeg->samples[y * picture.tile_width + x];
        samples[to] = static_cast<uint8_t>(sample & 0xFF);
        samples[to + 1] = static_cast<uint8_t>(sample >> 8);
      }
    }
  }
  return samples;
}

// Where a picture lies in a larger one.
struct Corner {
  uint64_t left = 0;
  uint64_t top = 0;
};

// Finds the first place where nearly all of some samples of `picture`, spread
// over it, are those of `whole`. Whoever uses it looks at all of them.
std::optional<Corner> FindPicture(std::span<const uint8_t> picture,
                                  uint64_t width, uint64_t rows,
                                  std::span<const uint8_t> whole,
                                  uint64_t whole_width, uint64_t whole_rows) {
  if (width > whole_width || rows > whole_rows) return std::nullopt;
  constexpr uint64_t kLooks = 256;
  constexpr size_t kMostOther = 32;
  struct Look {
    size_t whole = 0;
    uint8_t low = 0;
    uint8_t high = 0;
  };
  std::vector<Look> looks;
  for (uint64_t i = 0; i < kLooks; ++i) {
    // Every row and column has a turn, and no two looks are side by side.
    uint64_t x = (2 * i + 1) * 40'503 % 65'536 * width / 65'536;
    uint64_t y = (2 * i + 1) * rows / (2 * kLooks);
    size_t at = (y * width + x) * kSampleBytes;
    looks.push_back({.whole = (y * whole_width + x) * kSampleBytes,
                     .low = picture[at],
                     .high = picture[at + 1]});
  }
  uint64_t most_top = std::min(whole_rows - rows, kMostEdge);
  uint64_t most_left = std::min(whole_width - width, kMostEdge);
  for (uint64_t top = 0; top <= most_top; ++top) {
    for (uint64_t left = 0; left <= most_left; ++left) {
      size_t corner = (top * whole_width + left) * kSampleBytes;
      size_t others = 0;
      for (const Look &look : looks) {
        if (whole[corner + look.whole] == look.low &&
            whole[corner + look.whole + 1] == look.high) {
          continue;
        }
        if (++others > kMostOther) break;
      }
      if (others <= kMostOther) return Corner{.left = left, .top = top};
    }
  }
  return std::nullopt;
}

class RawPhotoPlanner {
 public:
  RawPhotoPlanner(const std::shared_ptr<const Bytes> &file,
                  const std::shared_ptr<Scratch> &scratch,
                  ContainerPlanner plan_inner, RawPhotoFacts &facts)
      : file_(file), plan_inner_(plan_inner), facts_(facts), plan_(scratch) {}

  absl::StatusOr<std::optional<ObjectPlan>> Run();

 private:
  // The file inside, and then its picture, if it has one that is an object.
  absl::Status PlanOriginal(const TiffField &field);
  absl::Status FindOriginalPicture(
      const std::shared_ptr<const Bytes> &original);

  // The object with the samples, once it is planned that a record makes them.
  absl::StatusOr<std::optional<ObjectId>> PlanSamples(
      std::shared_ptr<const Bytes> samples, uint64_t width,
      bool has_lenses = false);
  absl::Status PlanPlainPicture(const PlainPicture &picture, bool has_lenses);
  absl::Status PlanTiledPicture(const TilesOfPicture &picture);
  // What makes the tiles from `samples`. nullopt if fewer than half of them
  // come out of these.
  struct TilesRecord {
    std::shared_ptr<const Bytes> bytes;
    TileCounts counts;
  };
  absl::StatusOr<std::optional<TilesRecord>> RecordTiles(
      const TilesOfPicture &picture, const TiledPicture &layout,
      const Bytes &samples);
  // Plans the tiles with it. The object `source` has the samples.
  absl::Status PlanTiles(const TilesOfPicture &picture, TilesRecord record,
                         const ObjectId &source);

  // Whether nothing in the stretch has an object yet.
  bool IsFree(const Stretch &stretch) const;
  // Whether to look at the picture there, which has `size` bytes of samples.
  // Each is looked at once, and all together have no more than an archive may
  // unpack to: every directory of a small file may tell of one large picture.
  bool TakePicture(const Stretch &place, uint64_t size);
  absl::Status Gather();
  // The plan, if anything is made.
  absl::StatusOr<std::optional<ObjectPlan>> Finish();

  const std::shared_ptr<const Bytes> &file_;
  ContainerPlanner plan_inner_;
  RawPhotoFacts &facts_;
  ObjectPlan plan_;
  Tiff tiff_;

  struct Samples {
    std::shared_ptr<const Bytes> bytes;
    ObjectId object;
    uint64_t width = 0;
    uint64_t rows = 0;
  };
  // Of the file inside.
  std::optional<Samples> original_;

  // The objects that have stretches of the file, by where these begin. None
  // overlaps another.
  struct Placed {
    uint64_t size = 0;
    ObjectId object;
    // Where in the object the stretch is.
    uint64_t offset = 0;
  };
  std::map<uint64_t, Placed> placed_;
  // Where the pictures begin that were looked at.
  std::set<uint64_t> tried_;
};

bool RawPhotoPlanner::IsFree(const Stretch &stretch) const {
  // The header of the TIFF is of no picture. Lytro's is longer.
  if (stretch.size == 0 || stretch.offset < kTiffHeaderBytes ||
      !InRange(file_->size(), stretch.offset, stretch.size)) {
    return false;
  }
  auto after = placed_.lower_bound(stretch.offset);
  if (after != placed_.end() && after->first < stretch.offset + stretch.size) {
    return false;
  }
  if (after == placed_.begin()) return true;
  --after;
  return after->first + after->second.size <= stretch.offset;
}

bool RawPhotoPlanner::TakePicture(const Stretch &place, uint64_t size) {
  return IsFree(place) && tried_.insert(place.offset).second &&
         plan_.scratch()->TakeUnpacked(size);
}

absl::Status RawPhotoPlanner::PlanOriginal(const TiffField &field) {
  // Two directories may tell of one file.
  if (!IsFree({.offset = field.offset, .size = field.size})) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> value,
                   Slice(file_, field.offset, field.size));
  ASSIGN_OR_RETURN(std::optional<uint64_t> size, SizeOfDngOriginal(*value));
  if (!size.has_value() || !plan_.scratch()->TakeUnpacked(*size)) {
    ++facts_.other_originals;
    return absl::OkStatus();
  }
  std::optional<DngOriginal> unpacked;
  std::shared_ptr<const Bytes> record;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> original,
      plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &contents) {
        absl::StatusOr<std::shared_ptr<const Bytes>> made =
            plan_.scratch()->MakeFile(
                [&](const bedrock::FileDescriptor &out) -> absl::Status {
                  ASSIGN_OR_RETURN(unpacked,
                                   UnpackDngOriginal(value, contents, out));
                  return absl::OkStatus();
                });
        if (made.ok()) record = *std::move(made);
        return made.status();
      }));
  if (!unpacked.has_value()) {
    ++facts_.other_originals;
    return absl::OkStatus();
  }

  uint64_t packed_size = 0;
  std::vector<std::shared_ptr<const Bytes>> blocks;
  for (const DngOriginal::Block &block : unpacked->blocks) {
    ASSIGN_OR_RETURN(blocks.emplace_back(),
                     Slice(value, block.offset, block.size));
    packed_size += block.size;
  }
  ++facts_.originals;
  facts_.original_bytes += original->size();
  facts_.original_packed_bytes += packed_size;
  facts_.original_record_bytes += record->size();

  Content content = {.name = "", .bytes = original};
  ASSIGN_OR_RETURN(ObjectId original_id,
                   PlanContents(plan_, std::span(&content, 1), plan_inner_));
  ASSIGN_OR_RETURN(ObjectId record_id, plan_.Keep(std::move(record)));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                   Join(std::move(blocks)));
  ASSIGN_OR_RETURN(ObjectId packed_id,
                   plan_.Make({.function = DeflatePackFunction(),
                               .parameters = "",
                               .inputs = {original_id, record_id}},
                              std::move(packed)));
  uint64_t offset = 0;
  for (const DngOriginal::Block &block : unpacked->blocks) {
    Stretch place = {.offset = field.offset + block.offset, .size = block.size};
    // Damage may have two blocks in one place. The second one is stored as it
    // is.
    if (IsFree(place)) {
      placed_[place.offset] = {
          .size = place.size, .object = packed_id, .offset = offset};
    }
    offset += block.size;
  }
  return FindOriginalPicture(original);
}

absl::Status RawPhotoPlanner::FindOriginalPicture(
    const std::shared_ptr<const Bytes> &original) {
  absl::StatusOr<Tiff> tiff = ReadTiff(*original);
  if (absl::IsInvalidArgument(tiff.status())) return absl::OkStatus();
  RETURN_IF_ERROR(tiff.status());
  for (const TiffDirectory &directory : tiff->directories) {
    ASSIGN_OR_RETURN(std::optional<PlainPicture> picture,
                     PlainPictureOf(*original, *tiff, directory));
    if (!picture.has_value() ||
        picture->place.size > kMostSamples * kSampleBytes) {
      continue;
    }
    ASSIGN_OR_RETURN(
        std::shared_ptr<const Bytes> samples,
        Slice(original, picture->place.offset, picture->place.size));
    ASSIGN_OR_RETURN(ObjectId id, IdOf(*samples));
    if (!plan_.Has(id)) continue;
    original_ = {.bytes = std::move(samples),
                 .object = id,
                 .width = picture->width,
                 .rows = picture->rows};
    return absl::OkStatus();
  }
  return absl::OkStatus();
}

absl::StatusOr<std::optional<ObjectId>> RawPhotoPlanner::PlanSamples(
    std::shared_ptr<const Bytes> samples, uint64_t width, bool has_lenses) {
  bool is_written = false;
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> record,
                   plan_.scratch()->MakeFile(
                       [&](const bedrock::FileDescriptor &out) -> absl::Status {
                         ASSIGN_OR_RETURN(
                             is_written,
                             WriteSensorPicture({.has_lenses = has_lenses},
                                                *samples, width, out));
                         return absl::OkStatus();
                       }));
  // One of very short rows has more to say about its chunks than it saves.
  if (!is_written || record->size() >= samples->size()) return std::nullopt;
  ++facts_.pictures;
  facts_.picture_bytes += samples->size();
  facts_.record_bytes += record->size();
  ASSIGN_OR_RETURN(ObjectId record_id, plan_.Keep(std::move(record)));
  return plan_.Make(
      {.function = has_lenses ? LensPictureFunction() : SensorPictureFunction(),
       .parameters = "",
       .inputs = {record_id}},
      std::move(samples));
}

absl::Status RawPhotoPlanner::PlanPlainPicture(const PlainPicture &picture,
                                               bool has_lenses) {
  if (!TakePicture(picture.place, picture.place.size)) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> samples,
                   Slice(file_, picture.place.offset, picture.place.size));
  ASSIGN_OR_RETURN(std::optional<ObjectId> object,
                   PlanSamples(std::move(samples), picture.width, has_lenses));
  if (!object.has_value()) {
    ++facts_.other_pictures;
    return absl::OkStatus();
  }
  placed_[picture.place.offset] = {.size = picture.place.size,
                                   .object = *object};
  return absl::OkStatus();
}

absl::StatusOr<std::optional<RawPhotoPlanner::TilesRecord>>
RawPhotoPlanner::RecordTiles(const TilesOfPicture &picture,
                             const TiledPicture &layout, const Bytes &samples) {
  TileCounts counts;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> record,
      plan_.scratch()->MakeFile(
          [&](const bedrock::FileDescriptor &out) -> absl::Status {
            LosslessTilesWriter writer(layout, samples, out);
            for (uint64_t row = 0; row < layout.tiles_down(); ++row) {
              std::vector<std::vector<uint8_t>> tiles;
              for (uint64_t i = 0; i < layout.tiles_across(); ++i) {
                const Stretch &tile =
                    picture.tiles[row * layout.tiles_across() + i];
                ASSIGN_OR_RETURN(tiles.emplace_back(),
                                 ReadStretch(*file_, tile));
              }
              RETURN_IF_ERROR(writer.AddRow(tiles));
            }
            ASSIGN_OR_RETURN(counts, writer.Finish());
            return absl::OkStatus();
          }));
  if (counts.made < counts.kept) return std::nullopt;
  return TilesRecord{.bytes = std::move(record), .counts = counts};
}

absl::Status RawPhotoPlanner::PlanTiles(const TilesOfPicture &picture,
                                        TilesRecord record,
                                        const ObjectId &source) {
  facts_.made_tiles += record.counts.made;
  facts_.kept_tiles += record.counts.kept;
  // It is mostly the tables of the tiles, which are much alike.
  std::array<uint64_t, 1> groups = {record.bytes->size()};
  ASSIGN_OR_RETURN(ObjectId record_id,
                   plan_.Pack(std::move(record.bytes), groups));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> tiles,
                   Slice(file_, picture.place.offset, picture.place.size));
  ASSIGN_OR_RETURN(ObjectId object,
                   plan_.Make({.function = LosslessTilesFunction(),
                               .parameters = "",
                               .inputs = {source, record_id}},
                              std::move(tiles)));
  placed_[picture.place.offset] = {.size = picture.place.size,
                                   .object = object};
  ++facts_.tiled_pictures;
  return absl::OkStatus();
}

absl::Status RawPhotoPlanner::PlanTiledPicture(const TilesOfPicture &picture) {
  if (!TakePicture(picture.place,
                   picture.width * picture.rows * kSampleBytes)) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::optional<std::vector<uint8_t>> decoded,
                   DecodeTiles(*file_, picture));
  if (!decoded.has_value()) {
    ++facts_.other_pictures;
    return absl::OkStatus();
  }
  TiledPicture layout = {.stride = picture.width,
                         .width = picture.width,
                         .rows = picture.rows,
                         .tile_width = picture.tile_width,
                         .tile_rows = picture.tile_rows};
  if (original_.has_value()) {
    ASSIGN_OR_RETURN(
        std::vector<uint8_t> whole,
        ReadStretch(*original_->bytes,
                    {.offset = 0, .size = original_->bytes->size()}));
    std::optional<Corner> corner =
        FindPicture(*decoded, picture.width, picture.rows, whole,
                    original_->width, original_->rows);
    if (corner.has_value()) {
      TiledPicture inside = layout;
      inside.stride = original_->width;
      inside.left = corner->left;
      inside.top = corner->top;
      if (inside.IsSound()) {
        ASSIGN_OR_RETURN(std::optional<TilesRecord> record,
                         RecordTiles(picture, inside, *original_->bytes));
        if (record.has_value()) {
          ++facts_.pictures_of_original;
          return PlanTiles(picture, *std::move(record), original_->object);
        }
      }
    }
  }

  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> samples,
      plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &out) {
        return WriteBytes(out, 0, *decoded);
      }));
  decoded.reset();
  // Before the samples are planned: without the tiles nothing needs them.
  ASSIGN_OR_RETURN(std::optional<TilesRecord> record,
                   RecordTiles(picture, layout, *samples));
  std::optional<ObjectId> object;
  if (record.has_value()) {
    ASSIGN_OR_RETURN(object, PlanSamples(samples, picture.width));
  }
  if (!object.has_value()) {
    ++facts_.other_pictures;
    return absl::OkStatus();
  }
  return PlanTiles(picture, *std::move(record), *object);
}

absl::Status RawPhotoPlanner::Gather() {
  // The first input is what has no other object.
  std::vector<ObjectId> inputs;
  std::vector<GatheredPart> gathered;
  std::vector<std::shared_ptr<const Bytes>> rest;
  uint64_t rest_size = 0;
  uint64_t end = 0;
  size_t first_placed = 1;
  auto add_rest = [&](uint64_t until) -> absl::Status {
    if (until == end) return absl::OkStatus();
    ASSIGN_OR_RETURN(rest.emplace_back(), Slice(file_, end, until - end));
    gathered.push_back({.input = 0, .offset = rest_size, .size = until - end});
    rest_size += until - end;
    return absl::OkStatus();
  };
  for (const auto &[offset, placed] : placed_) {
    RETURN_IF_ERROR(add_rest(offset));
    auto input = absl::c_find(inputs, placed.object);
    if (input == inputs.end()) input = inputs.insert(input, placed.object);
    gathered.push_back(
        {.input = first_placed + static_cast<size_t>(input - inputs.begin()),
         .offset = placed.offset,
         .size = placed.size});
    end = offset + placed.size;
  }
  RETURN_IF_ERROR(add_rest(file_->size()));
  // There is a rest: the header of the file.
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> joined, Join(std::move(rest)));
  // It may have the same picture as a JPEG, as cameras show it.
  const Content content = {
      .name = "rest", .bytes = std::move(joined), .has_gaps = true};
  ASSIGN_OR_RETURN(ObjectId rest_id,
                   PlanContents(plan_, std::span(&content, 1), plan_inner_));
  inputs.insert(inputs.begin(), rest_id);
  return plan_
      .Make({.function = ShortGatherFunction(),
             .parameters = ShortGatherParameters(gathered),
             .inputs = std::move(inputs)},
            file_)
      .status();
}

absl::StatusOr<std::optional<ObjectPlan>> RawPhotoPlanner::Run() {
  ASSIGN_OR_RETURN(std::optional<LytroPicture> lytro, FindLytroPicture(*file_));
  if (lytro.has_value()) {
    RETURN_IF_ERROR(PlanPlainPicture(
        {.width = lytro->width,
         .rows = lytro->rows,
         .place = {.offset = lytro->offset, .size = lytro->size}},
        /*has_lenses=*/true));
    return Finish();
  }
  absl::StatusOr<Tiff> tiff = ReadTiff(*file_);
  if (absl::IsInvalidArgument(tiff.status())) return std::nullopt;
  RETURN_IF_ERROR(tiff.status());
  tiff_ = *std::move(tiff);
  // The original first: pictures are made from the one in it.
  for (const TiffDirectory &directory : tiff_.directories) {
    const TiffField *original = directory.Find(kTiffOriginalFile);
    if (original != nullptr) RETURN_IF_ERROR(PlanOriginal(*original));
  }
  for (const TiffDirectory &directory : tiff_.directories) {
    ASSIGN_OR_RETURN(std::optional<PlainPicture> plain,
                     PlainPictureOf(*file_, tiff_, directory));
    if (plain.has_value()) {
      RETURN_IF_ERROR(PlanPlainPicture(*plain, /*has_lenses=*/false));
    }
    ASSIGN_OR_RETURN(std::optional<TilesOfPicture> tiles,
                     TilesOf(*file_, tiff_, directory));
    if (tiles.has_value()) RETURN_IF_ERROR(PlanTiledPicture(*tiles));
  }
  return Finish();
}

absl::StatusOr<std::optional<ObjectPlan>> RawPhotoPlanner::Finish() {
  if (placed_.empty()) return std::nullopt;
  ++facts_.files;
  RETURN_IF_ERROR(Gather());
  return std::move(plan_);
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanRawPhoto(
    const std::shared_ptr<const Bytes> &file,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    RawPhotoFacts &facts) {
  return RawPhotoPlanner(file, scratch, plan_inner, facts).Run();
}

}  // namespace refold
