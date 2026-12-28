// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_disc.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/gamecube_map.h"
#include "refold/gamecube_padding.h"

namespace refold {
namespace {

// Where the headers have what is needed here. All numbers are big-endian.
constexpr size_t kMagicAt = 0x1C;
constexpr uint32_t kMagic = 0xC2339F3D;
constexpr size_t kProgramAt = 0x420;
constexpr size_t kTableAt = 0x424;
constexpr size_t kTableSizeAt = 0x428;
// The second header, and the program that loads the main one.
constexpr uint64_t kLoaderAt = 0x2440;
constexpr uint64_t kLoaderHeaderBytes = 0x20;
constexpr size_t kLoaderSizeAt = 0x14;
constexpr size_t kTrailerSizeAt = 0x18;
// The main program has a header that says where its sections are.
constexpr uint64_t kProgramHeaderBytes = 0x100;
constexpr size_t kSections = 18;
constexpr size_t kSectionSizesAt = 0x90;

constexpr size_t kEntryBytes = 12;
// Far more than the table of any disc has.
constexpr uint64_t kMaxTableBytes = uint64_t{64} << 20;

// Shorter runs cost more in the map than they save. Those of one byte may be
// shorter, as 28 zeros lie after each file of most discs.
constexpr uint64_t kLeastRun = 32;
constexpr uint64_t kLeastFill = 16;

struct Extent {
  uint64_t begin = 0;
  uint64_t end = 0;
};

uint32_t NumberAt(std::span<const uint8_t> bytes, size_t at) {
  uint32_t number = 0;
  for (uint8_t byte : bytes.subspan(at, sizeof(number))) {
    number = (number << 8) | byte;
  }
  return number;
}

// What lies there, as far as the image goes.
absl::StatusOr<std::vector<uint8_t>> ReadFrom(const Bytes &image,
                                              uint64_t offset, uint64_t size) {
  uint64_t begin = std::min(offset, image.size());
  std::vector<uint8_t> bytes(
      static_cast<size_t>(std::min(size, image.size() - begin)));
  RETURN_IF_ERROR(image.ReadAt(begin, bytes));
  return bytes;
}

// What the disc says is used, some of it perhaps twice or beyond its end.
struct Used {
  std::vector<Extent> system;
  std::vector<Extent> files;
};

absl::StatusOr<Used> FindUsed(const Bytes &image,
                              std::span<const uint8_t> header) {
  Used used;
  used.system.push_back({.begin = 0, .end = kLoaderAt});

  ASSIGN_OR_RETURN(std::vector<uint8_t> loader,
                   ReadFrom(image, kLoaderAt, kLoaderHeaderBytes));
  if (loader.size() == kLoaderHeaderBytes) {
    used.system.push_back({.begin = kLoaderAt,
                           .end = kLoaderAt + kLoaderHeaderBytes +
                                  uint64_t{NumberAt(loader, kLoaderSizeAt)} +
                                  NumberAt(loader, kTrailerSizeAt)});
  }

  uint64_t program_at = NumberAt(header, kProgramAt);
  ASSIGN_OR_RETURN(std::vector<uint8_t> program,
                   ReadFrom(image, program_at, kProgramHeaderBytes));
  if (program.size() == kProgramHeaderBytes) {
    uint64_t size = kProgramHeaderBytes;
    for (size_t i = 0; i < kSections; ++i) {
      uint64_t begin = NumberAt(program, i * sizeof(uint32_t));
      size = std::max(
          size,
          begin + NumberAt(program, kSectionSizesAt + i * sizeof(uint32_t)));
    }
    used.system.push_back({.begin = program_at, .end = program_at + size});
  }

  uint64_t table_at = NumberAt(header, kTableAt);
  uint64_t table_size = NumberAt(header, kTableSizeAt);
  used.system.push_back({.begin = table_at, .end = table_at + table_size});
  ASSIGN_OR_RETURN(
      std::vector<uint8_t> table,
      ReadFrom(image, table_at, std::min(table_size, kMaxTableBytes)));
  if (table.size() < kEntryBytes) return used;
  // The first entry is the root, and its size is the number of all entries.
  size_t entries =
      std::min<size_t>(NumberAt(table, 8), table.size() / kEntryBytes);
  for (size_t i = 1; i < entries; ++i) {
    std::span<const uint8_t> entry =
        std::span<const uint8_t>(table).subspan(i * kEntryBytes, kEntryBytes);
    if (entry[0] != 0) continue;  // A directory.
    uint64_t begin = NumberAt(entry, 4);
    used.files.push_back({.begin = begin, .end = begin + NumberAt(entry, 8)});
  }
  return used;
}

// Gives each byte of a disc to the first extent that has it.
class Claims {
 public:
  explicit Claims(uint64_t size) {
    if (size != 0) free_.emplace(0, size);
  }

  // What of `wanted` no one had yet.
  std::vector<Extent> Take(Extent wanted) {
    std::vector<Extent> taken;
    if (wanted.begin >= wanted.end) return taken;
    auto next = free_.upper_bound(wanted.begin);
    if (next != free_.begin() && std::prev(next)->second > wanted.begin) {
      --next;
    }
    while (next != free_.end() && next->first < wanted.end) {
      Extent had = {.begin = next->first, .end = next->second};
      next = free_.erase(next);
      Extent got = {.begin = std::max(had.begin, wanted.begin),
                    .end = std::min(had.end, wanted.end)};
      taken.push_back(got);
      if (had.begin < got.begin) free_.emplace(had.begin, got.begin);
      if (got.end < had.end) free_.emplace(got.end, had.end);
    }
    return taken;
  }

  // In their order, from their first byte to their end. None is empty.
  const std::map<uint64_t, uint64_t> &free() const { return free_; }

 private:
  std::map<uint64_t, uint64_t> free_;
};

// Far more than any disc has files. Maps are held in memory, and their pieces.
constexpr uint64_t kMaxPieces = uint64_t{1} << 20;
constexpr uint64_t kMaxMapBytes =
    kMaxPieces * 2 * std::tuple_size_v<decltype(ShortBytes::bytes)>;

absl::Status TooManyPieces() {
  return absl::InvalidArgumentError(
      "an image of a GameCube disc in too many pieces");
}

// The map: the seed, the number of pieces, and of each the numbers of
// CodeGameCubePiece, the second one of a fill as one byte and of padding not at
// all. Then a hash of all that.
std::string EncodeMap(uint32_t seed, std::span<const GameCubePiece> pieces) {
  std::string map;
  AppendNumber(map, seed);
  AppendNumber(map, pieces.size());
  uint64_t data_end = 0;
  for (const GameCubePiece &piece : pieces) {
    CodedGameCubePiece coded = CodeGameCubePiece(piece, data_end);
    AppendShortNumber(map, coded.size_and_kind);
    switch (piece.kind) {
      case GameCubePieceKind::kData:
        AppendShortNumber(map, coded.value);
        data_end = piece.value + piece.size;
        break;
      case GameCubePieceKind::kPadding:
        break;
      case GameCubePieceKind::kFill:
        map.push_back(static_cast<char>(coded.value));
        break;
    }
  }
  AppendHash(map);
  return map;
}

class Fill : public Bytes {
 public:
  Fill(uint8_t byte, uint64_t size) : byte_(byte), size_(size) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    std::ranges::fill(out, byte_);
    return absl::OkStatus();
  }

 private:
  uint8_t byte_;
  uint64_t size_;
};

absl::Status DamagedMap() {
  return absl::DataLossError("a damaged map of a GameCube disc");
}

// A disc, and what it is made from beside the inputs.
class Disc : public Bytes {
 public:
  // Opens the parts of it that `map` names.
  static absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view map, std::unique_ptr<const Bytes> data);

  uint64_t size() const override { return parts_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return parts_->ReadAt(offset, out);
  }

 private:
  Disc(std::unique_ptr<const Bytes> data, uint32_t seed)
      : data_(std::move(data)), padding_(seed) {}

  const std::unique_ptr<const Bytes> data_;
  const DiscPadding padding_;
  // They read the two before.
  std::unique_ptr<const Bytes> parts_;
};

absl::StatusOr<std::unique_ptr<const Bytes>> Disc::Open(
    std::string_view map, std::unique_ptr<const Bytes> data) {
  if (!TakeHash(map)) return DamagedMap();
  Decoder decoder = {.left = map};
  uint32_t seed = decoder.Number32();
  uint64_t count = decoder.Number();
  if (!decoder.ok || count > kMaxPieces) return DamagedMap();
  std::unique_ptr<Disc> disc(new Disc(std::move(data), seed));
  std::vector<std::unique_ptr<const Bytes>> parts;
  parts.reserve(static_cast<size_t>(count));
  uint64_t at = 0;
  uint64_t data_end = 0;
  for (; count != 0; --count) {
    CodedGameCubePiece coded = {.size_and_kind = decoder.ShortNumber(),
                                .value = 0};
    // What it is made of is known before what its value is.
    std::optional<GameCubePiece> piece =
        DecodeGameCubePiece(coded, at, data_end);
    if (!decoder.ok || !piece.has_value()) return DamagedMap();
    switch (piece->kind) {
      case GameCubePieceKind::kData: {
        coded.value = decoder.ShortNumber();
        piece = DecodeGameCubePiece(coded, at, data_end);
        if (!decoder.ok || !piece.has_value()) return DamagedMap();
        ASSIGN_OR_RETURN(parts.emplace_back(),
                         Slice(*disc->data_, piece->value, piece->size));
        data_end = piece->value + piece->size;
        break;
      }
      case GameCubePieceKind::kPadding:
        parts.push_back(PaddingBytes(disc->padding_, at, piece->size));
        break;
      case GameCubePieceKind::kFill: {
        std::string_view byte = decoder.Bytes(1);
        if (byte.empty()) return DamagedMap();
        parts.push_back(
            std::make_unique<Fill>(static_cast<uint8_t>(byte[0]), piece->size));
        break;
      }
    }
    at += piece->size;
  }
  if (!decoder.left.empty()) return DamagedMap();
  ASSIGN_OR_RETURN(disc->parts_, Join(std::move(parts)));
  return disc;
}

class DiscOpener : public Function {
 public:
  std::string_view name() const override { return "gamecube-disc"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (!parameters.empty() || inputs.empty()) {
      return absl::DataLossError("a damaged recipe for a GameCube disc");
    }
    if (inputs[0]->size() > kMaxMapBytes) return DamagedMap();
    ASSIGN_OR_RETURN(std::vector<uint8_t> map,
                     ReadFrom(*inputs[0], 0, inputs[0]->size()));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> data,
                     Join(inputs.subspan(1)));
    return Disc::Open(std::string(map.begin(), map.end()), std::move(data));
  }
  // The map is read when it is opened.
  bool keeps_work() const override { return true; }
};

// Finds in what no file has the runs of padding and of one byte.
class GapScanner {
 public:
  GapScanner(const Bytes &image, uint32_t seed)
      : image_(image), padding_(seed) {}

  // Whether all of `extent` is padding, and it is not tiny.
  absl::StatusOr<bool> IsPadding(Extent extent) {
    if (extent.end - extent.begin < kLeastRun) return false;
    while (extent.begin < extent.end) {
      size_t count = NextPart(extent);
      RETURN_IF_ERROR(ReadPart(extent.begin, count));
      if (!std::ranges::equal(std::span(actual_).first(count),
                              std::span(expected_).first(count))) {
        return false;
      }
      extent.begin += count;
    }
    return true;
  }

  // Appends the pieces of `gap`. Of kData, the value is not set.
  absl::Status Scan(Extent gap, std::vector<GameCubePiece> &pieces) {
    size_t first = pieces.size();
    uint64_t run_begin = gap.begin;
    std::optional<GapRun> run;
    while (gap.begin < gap.end) {
      size_t count = NextPart(gap);
      RETURN_IF_ERROR(ReadPart(gap.begin, count));
      for (size_t i = 0; i < count; ++i) {
        if (run.has_value() && run->Step(actual_[i], expected_[i])) continue;
        if (run.has_value()) {
          Add(run_begin, *run, first, pieces);
          if (pieces.size() > kMaxPieces) return TooManyPieces();
        }
        run_begin = gap.begin + i;
        run = GapRun::Start(actual_[i], expected_[i]);
      }
      gap.begin += count;
    }
    if (run.has_value()) Add(run_begin, *run, first, pieces);
    return absl::OkStatus();
  }

 private:
  static size_t NextPart(Extent extent) {
    return static_cast<size_t>(
        std::min<uint64_t>(extent.end - extent.begin,
                           kPaddingStretch - extent.begin % kPaddingStretch));
  }

  // Of `count` bytes, what the image has and what padding would be.
  absl::Status ReadPart(uint64_t offset, size_t count) {
    RETURN_IF_ERROR(image_.ReadAt(offset, std::span(actual_).first(count)));
    padding_.Read(offset, std::span(expected_).first(count));
    return absl::OkStatus();
  }

  // Data goes on in the piece before it, if that is of the same gap.
  static void Add(uint64_t begin, const GapRun &run, size_t first,
                  std::vector<GameCubePiece> &pieces) {
    GameCubePiece piece = {.begin = begin,
                           .size = run.size,
                           .kind = GameCubePieceKind::kPadding,
                           .value = 0};
    if (run.size < (run.is_padding ? kLeastRun : kLeastFill)) {
      piece.kind = GameCubePieceKind::kData;
      if (pieces.size() > first &&
          pieces.back().kind == GameCubePieceKind::kData) {
        pieces.back().size += piece.size;
        return;
      }
    } else if (!run.is_padding) {
      piece.kind = GameCubePieceKind::kFill;
      piece.value = run.byte;
    }
    pieces.push_back(piece);
  }

  const Bytes &image_;
  DiscPadding padding_;
  std::array<uint8_t, kPaddingStretch> actual_{};
  std::array<uint8_t, kPaddingStretch> expected_{};
};

// Collects the data, and the pieces that are made of it.
class DataBuilder {
 public:
  DataBuilder(std::shared_ptr<const Bytes> image,
              std::vector<GameCubePiece> &pieces)
      : image_(std::move(image)), pieces_(pieces) {}

  absl::Status Add(Extent extent) {
    pieces_.push_back({.begin = extent.begin,
                       .size = extent.end - extent.begin,
                       .kind = GameCubePieceKind::kData,
                       .value = end_});
    end_ += extent.end - extent.begin;
    while (extent.begin < extent.end) {
      uint64_t count =
          std::min(extent.end - extent.begin, kDataPart - part_bytes_);
      ASSIGN_OR_RETURN(slices_.emplace_back(),
                       Slice(image_, extent.begin, count));
      extent.begin += count;
      part_bytes_ += count;
      if (part_bytes_ == kDataPart) RETURN_IF_ERROR(EndPart());
    }
    return absl::OkStatus();
  }

  absl::Status EndPart() {
    if (slices_.empty()) return absl::OkStatus();
    ASSIGN_OR_RETURN(data_.emplace_back(), Join(std::exchange(slices_, {})));
    part_bytes_ = 0;
    return absl::OkStatus();
  }

  std::vector<std::shared_ptr<const Bytes>> Take() { return std::move(data_); }

 private:
  std::shared_ptr<const Bytes> image_;
  std::vector<GameCubePiece> &pieces_;
  std::vector<std::shared_ptr<const Bytes>> data_;
  std::vector<std::shared_ptr<const Bytes>> slices_;
  uint64_t part_bytes_ = 0;
  uint64_t end_ = 0;
};

}  // namespace

bool IsGameCubeDisc(std::span<const uint8_t> front) {
  return front.size() >= kGameCubeHeaderBytes &&
         NumberAt(front, kMagicAt) == kMagic;
}

absl::StatusOr<SplitDisc> SplitGameCubeDisc(
    const std::shared_ptr<const Bytes> &image) {
  ASSIGN_OR_RETURN(std::vector<uint8_t> header,
                   ReadFrom(*image, 0, kGameCubeHeaderBytes));
  if (!IsGameCubeDisc(header) || image->size() > kMaxGameCubeBytes) {
    return absl::InvalidArgumentError("not the image of a GameCube disc");
  }
  uint32_t seed =
      PaddingSeed(std::span<const uint8_t>(header).first<kPaddingSeedBytes>());
  ASSIGN_OR_RETURN(Used used, FindUsed(*image, header));

  SplitDisc split;
  std::vector<GameCubePiece> pieces;
  DataBuilder data(image, pieces);
  Claims claims(image->size());
  // Each by itself: images of one disc may differ in one and not in another.
  for (Extent wanted : used.system) {
    for (Extent extent : claims.Take(wanted)) {
      RETURN_IF_ERROR(data.Add(extent));
    }
    RETURN_IF_ERROR(data.EndPart());
  }
  GapScanner scanner(*image, seed);
  std::vector<Extent> files;
  for (Extent wanted : used.files) {
    std::vector<Extent> taken = claims.Take(wanted);
    for (Extent extent : taken) {
      // Some discs have files of padding alone, which a program that moves the
      // files leaves out.
      ASSIGN_OR_RETURN(bool is_padding, scanner.IsPadding(extent));
      if (!is_padding) {
        files.push_back(extent);
        continue;
      }
      uint64_t size = extent.end - extent.begin;
      split.padding_bytes += size;
      pieces.push_back({.begin = extent.begin,
                        .size = size,
                        .kind = GameCubePieceKind::kPadding,
                        .value = 0});
    }
  }

  std::vector<GameCubePiece> found;
  for (const auto &[begin, end] : claims.free()) {
    RETURN_IF_ERROR(scanner.Scan({.begin = begin, .end = end}, found));
  }
  for (const GameCubePiece &piece : found) {
    if (piece.kind == GameCubePieceKind::kData) {
      RETURN_IF_ERROR(
          data.Add({.begin = piece.begin, .end = piece.begin + piece.size}));
      continue;
    }
    (piece.kind == GameCubePieceKind::kPadding ? split.padding_bytes
                                               : split.filled_bytes) +=
        piece.size;
    pieces.push_back(piece);
  }
  RETURN_IF_ERROR(data.EndPart());

  for (Extent extent : files) RETURN_IF_ERROR(data.Add(extent));
  RETURN_IF_ERROR(data.EndPart());

  absl::c_sort(pieces, [](const GameCubePiece &a, const GameCubePiece &b) {
    return a.begin < b.begin;
  });
  if (pieces.size() > kMaxPieces) return TooManyPieces();
  Coverage coverage = {.size = image->size(), .covered = 0};
  for (const GameCubePiece &piece : pieces) {
    if (piece.begin != coverage.covered || !coverage.Step(piece.size)) {
      return absl::InternalError("the pieces of a disc do not cover it");
    }
  }
  if (coverage.covered != coverage.size) {
    return absl::InternalError("the pieces of a disc do not cover it");
  }
  split.map = EncodeMap(seed, pieces);
  split.data = data.Take();
  return split;
}

std::shared_ptr<const Function> GameCubeDiscFunction() {
  return std::make_shared<DiscOpener>();
}

}  // namespace refold
