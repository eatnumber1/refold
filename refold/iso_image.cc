// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/iso_image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/fields.h"

namespace refold {
namespace {

constexpr uint64_t kSectorBytes = 2'048;
constexpr uint64_t kFirstDescriptor = 16;
// Discs have a handful.
constexpr uint64_t kMostDescriptors = 64;
constexpr uint8_t kPrimary = 1;
constexpr uint8_t kLast = 255;

constexpr size_t kBlockSizeAt = 128;
constexpr size_t kRootAt = 156;
// Of a record without its name.
constexpr size_t kRecordBytes = 33;

constexpr uint8_t kIsDirectory = 1U << 1;
constexpr uint8_t kGoesOn = 1U << 7;

// All directories of an image together, and the names with their directories
// that they come to. That is enough for a million files, and bounds what a
// damaged image costs.
constexpr uint64_t kMostListBytes = uint64_t{1} << 27;

struct Record {
  uint8_t attribute_blocks = 0;
  uint32_t block = 0;
  uint32_t size = 0;
  uint8_t flags = 0;
  bool is_interleaved = false;
  std::string_view name;
};

// `bytes` has the whole record, and at least kRecordBytes.
Record ReadRecord(std::span<const uint8_t> bytes) {
  Fields fields(bytes.subspan(1));
  Record record;
  record.attribute_blocks = fields.U8();
  // Each number is there twice, the second time with the highest byte first.
  record.block = fields.U32();
  fields.Take(4);
  record.size = fields.U32();
  fields.Take(4 + 7);
  record.flags = fields.U8();
  record.is_interleaved = fields.U8() != 0;
  fields.Take(1 + 4);
  std::span<const uint8_t> name = fields.Take(fields.U8());
  record.name = {reinterpret_cast<const char *>(name.data()), name.size()};
  return record;
}

// Without ";1", and the dot of a name that has no extension.
std::string_view PlainName(std::string_view name) {
  name = name.substr(0, name.find(';'));
  if (name.ends_with('.')) name.remove_suffix(1);
  return name;
}

struct Volume {
  uint64_t block_bytes = 0;
  Record root;
};

absl::StatusOr<std::optional<Volume>> FindVolume(const Bytes &image) {
  for (uint64_t i = 0; i < kMostDescriptors; ++i) {
    std::array<uint8_t, kSectorBytes> sector;
    uint64_t offset = (kFirstDescriptor + i) * kSectorBytes;
    if (image.size() < offset + sector.size()) return std::nullopt;
    RETURN_IF_ERROR(image.ReadAt(offset, sector));
    constexpr std::string_view kMark = "CD001";
    if (!std::ranges::equal(std::span(sector).subspan(1, kMark.size()), kMark,
                            {}, {},
                            [](char c) { return static_cast<uint8_t>(c); })) {
      return std::nullopt;
    }
    if (sector[0] == kLast) return std::nullopt;
    if (sector[0] != kPrimary) continue;
    Volume volume = {
        .block_bytes = Fields(std::span(sector).subspan(kBlockSizeAt)).U16(),
        .root = ReadRecord(std::span(sector).subspan(kRootAt))};
    if (volume.block_bytes != 512 && volume.block_bytes != 1'024 &&
        volume.block_bytes != kSectorBytes) {
      return std::nullopt;
    }
    return volume;
  }
  return std::nullopt;
}

class Finder {
 public:
  Finder(const Bytes &image, uint64_t block_bytes)
      : image_(image), block_bytes_(block_bytes) {}

  // False if there is too much in them to be true.
  absl::StatusOr<bool> Find(const Record &root) {
    AddDirectory(root, "");
    while (!directories_.empty()) {
      IsoFile directory = std::move(directories_.back());
      directories_.pop_back();
      if (!Take(directory.size)) return false;
      ASSIGN_OR_RETURN(bool is_read, Read(directory));
      if (!is_read) return false;
    }
    return true;
  }

  std::vector<IsoFile> TakeFiles() {
    std::ranges::sort(files_, {}, [](const IsoFile &file) {
      return std::tuple(file.offset, ~file.size, std::string_view(file.name));
    });
    std::vector<IsoFile> apart;
    uint64_t end = 0;
    for (IsoFile &file : files_) {
      if (file.offset < end) continue;
      end = file.offset + file.size;
      apart.push_back(std::move(file));
    }
    return apart;
  }

 private:
  // Where the extent lies. nullopt if the image does not have all of it.
  std::optional<IsoFile> PlaceOf(const Record &record, std::string name) const {
    uint64_t offset =
        (uint64_t{record.block} + record.attribute_blocks) * block_bytes_;
    if (record.size == 0 || record.is_interleaved || offset > image_.size() ||
        record.size > image_.size() - offset) {
      return std::nullopt;
    }
    return IsoFile{
        .name = std::move(name), .offset = offset, .size = record.size};
  }

  bool Take(uint64_t bytes) {
    if (bytes > left_) return false;
    left_ -= bytes;
    return true;
  }

  void AddDirectory(const Record &record, std::string name) {
    std::optional<IsoFile> place = PlaceOf(record, std::move(name));
    // One that is its own parent, say.
    if (!place.has_value() || !seen_.insert(place->offset).second) return;
    directories_.push_back(*std::move(place));
  }

  // False if it has too much.
  absl::StatusOr<bool> Read(const IsoFile &directory) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadAt(image_, directory.offset, directory.size));
    // A file of 4 GiB or more has several extents, one after the other.
    std::optional<IsoFile> file;
    bool goes_on = false;
    std::span<const uint8_t> left = bytes;
    while (!left.empty()) {
      size_t size = left[0];
      if (size == 0) {
        // No record goes over the end of a sector.
        size_t to_next =
            kSectorBytes - (bytes.size() - left.size()) % kSectorBytes;
        left = left.subspan(std::min(to_next, left.size()));
        continue;
      }
      if (size <= kRecordBytes || size > left.size()) break;
      Record record = ReadRecord(left.first(size));
      left = left.subspan(size);
      // The directory itself, and its parent.
      if (record.name == std::string_view("\0", 1) || record.name == "\1") {
        continue;
      }
      if (!Take(directory.name.size() + record.name.size())) return false;
      std::string name =
          absl::StrCat(directory.name, directory.name.empty() ? "" : "/",
                       PlainName(record.name));
      if ((record.flags & kIsDirectory) != 0) {
        AddDirectory(record, std::move(name));
        continue;
      }
      std::optional<IsoFile> extent = PlaceOf(record, std::move(name));
      if (!goes_on) {
        file = std::move(extent);
      } else if (file.has_value()) {
        if (extent.has_value() && extent->offset == file->offset + file->size) {
          file->size += extent->size;
        } else {
          file.reset();
        }
      }
      goes_on = (record.flags & kGoesOn) != 0;
      if (!goes_on && file.has_value()) files_.push_back(*std::move(file));
    }
    return true;
  }

  const Bytes &image_;
  const uint64_t block_bytes_;
  std::vector<IsoFile> directories_;
  // Where those that were found begin.
  absl::flat_hash_set<uint64_t> seen_;
  uint64_t left_ = kMostListBytes;
  std::vector<IsoFile> files_;
};

}  // namespace

absl::StatusOr<std::optional<std::vector<IsoFile>>> FindIsoFiles(
    const Bytes &image) {
  ASSIGN_OR_RETURN(std::optional<Volume> volume, FindVolume(image));
  if (!volume.has_value()) return std::nullopt;
  Finder finder(image, volume->block_bytes);
  ASSIGN_OR_RETURN(bool is_whole, finder.Find(volume->root));
  if (!is_whole) return std::nullopt;
  return finder.TakeFiles();
}

}  // namespace refold
