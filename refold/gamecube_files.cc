// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_files.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/gamecube_padding.h"
#include "refold/opened_objects.h"

namespace refold {
namespace {

constexpr size_t kProgramAt = 0x420;
constexpr size_t kTableAt = 0x424;
constexpr size_t kTableSizeAt = 0x428;
constexpr size_t kHeaderBytes = 0x440;
constexpr uint64_t kLoaderAt = 0x2440;
constexpr uint64_t kLoaderHeaderBytes = 0x20;
constexpr size_t kLoaderSizeAt = 0x14;
constexpr uint64_t kProgramHeaderBytes = 0x100;
constexpr size_t kSections = 18;
constexpr size_t kSectionSizesAt = 0x90;
constexpr size_t kEntryBytes = 12;
constexpr uint64_t kMaxTableBytes = uint64_t{64} << 20;
constexpr uint64_t kStretches = 4;
constexpr uint64_t kAlignment = 32;

uint32_t NumberAt(std::span<const uint8_t> bytes, size_t at) {
  uint32_t number = 0;
  for (uint8_t byte : bytes.subspan(at, 4)) number = number << 8 | byte;
  return number;
}

std::string KindOf(std::string_view name) {
  constexpr size_t kMostLetters = 4;
  size_t point = name.rfind('.');
  if (point == std::string_view::npos || point == 0) return "other";
  std::string_view end = name.substr(point + 1);
  if (end.empty() || end.size() > kMostLetters ||
      !absl::c_all_of(end, [](char letter) {
        return absl::ascii_isalnum(static_cast<unsigned char>(letter));
      })) {
    return "other";
  }
  return absl::AsciiStrToLower(name.substr(point));
}

struct Extent {
  uint64_t begin = 0;
  uint64_t size = 0;
};

// The loader and the main program, without the headers that say where they are.
absl::StatusOr<std::vector<Extent>> FindPrograms(
    const Bytes &image, std::span<const uint8_t> header) {
  std::vector<Extent> found;
  auto add = [&](uint64_t begin, uint64_t size) {
    if (begin <= image.size() && size <= image.size() - begin) {
      found.push_back({.begin = begin, .size = size});
    }
  };
  std::array<uint8_t, kLoaderHeaderBytes> loader{};
  RETURN_IF_ERROR(image.ReadAt(kLoaderAt, loader));
  add(kLoaderAt + kLoaderHeaderBytes, NumberAt(loader, kLoaderSizeAt));

  uint64_t program_at = NumberAt(header, kProgramAt);
  std::array<uint8_t, kProgramHeaderBytes> program{};
  if (program_at > image.size() - program.size()) return found;
  RETURN_IF_ERROR(image.ReadAt(program_at, program));
  uint64_t end = kProgramHeaderBytes;
  for (size_t i = 0; i < kSections; ++i) {
    uint64_t begin = NumberAt(program, i * sizeof(uint32_t));
    end = std::max(
        end, begin + NumberAt(program, kSectionSizesAt + i * sizeof(uint32_t)));
  }
  add(program_at + kProgramHeaderBytes, end - kProgramHeaderBytes);
  return found;
}

absl::StatusOr<bool> IsPadding(const Bytes &image, const DiscPadding &padding,
                               Extent extent) {
  std::array<uint8_t, kPaddingStretch> actual{};
  std::array<uint8_t, kPaddingStretch> expected{};
  while (extent.size != 0) {
    size_t count =
        static_cast<size_t>(std::min<uint64_t>(extent.size, actual.size()));
    RETURN_IF_ERROR(image.ReadAt(extent.begin, std::span(actual).first(count)));
    padding.Read(extent.begin, std::span(expected).first(count));
    if (!std::ranges::equal(std::span(actual).first(count),
                            std::span(expected).first(count))) {
      return false;
    }
    extent.begin += count;
    extent.size -= count;
  }
  return true;
}

// Whether no file before had any of `extent`. If so, this one has it.
bool Claim(std::map<uint64_t, uint64_t> &ends, const Extent &extent) {
  uint64_t end = extent.begin + extent.size;
  auto next = ends.lower_bound(end);
  if (next != ends.begin() && std::prev(next)->second > extent.begin) {
    return false;
  }
  ends.emplace(extent.begin, end);
  return true;
}

absl::StatusOr<std::unique_ptr<const Bytes>> SampleOf(
    std::unique_ptr<const Bytes> all, uint64_t size) {
  if (all->size() <= size) return all;
  uint64_t length = size / kStretches / kAlignment * kAlignment;
  uint64_t step =
      (all->size() - length) / (kStretches - 1) / kAlignment * kAlignment;
  std::vector<std::unique_ptr<const Bytes>> stretches;
  for (uint64_t i = 0; i < kStretches; ++i) {
    ASSIGN_OR_RETURN(stretches.emplace_back(), Slice(*all, step * i, length));
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> sample,
                   Join(std::move(stretches)));
  OpenedObjects read;
  read.Add(std::move(all));
  return OpenedObjects::Join(std::move(sample), std::move(read));
}

}  // namespace

absl::StatusOr<std::vector<FilesOfAKind>> SortGameCubeFiles(
    const Bytes &image, uint64_t sample_size) {
  std::array<uint8_t, kHeaderBytes> header{};
  if (image.size() < kLoaderAt + kLoaderHeaderBytes) {
    return absl::InvalidArgumentError("it is too short for a disc");
  }
  RETURN_IF_ERROR(image.ReadAt(0, header));
  uint64_t table_at = NumberAt(header, kTableAt);
  uint64_t table_size = NumberAt(header, kTableSizeAt);
  if (table_size < kEntryBytes || table_size > kMaxTableBytes ||
      table_at > image.size() || table_size > image.size() - table_at) {
    return absl::InvalidArgumentError("the disc has no table of files");
  }
  std::vector<uint8_t> room(table_size);
  RETURN_IF_ERROR(image.ReadAt(table_at, room));
  std::span<const uint8_t> table = room;
  // The first entry is the root, and its size is the number of all entries. The
  // names follow the last one.
  uint64_t entries = NumberAt(table, 8);
  if (entries > table_size / kEntryBytes) {
    return absl::InvalidArgumentError("the table of files is cut short");
  }
  std::span<const uint8_t> name_bytes = table.subspan(entries * kEntryBytes);
  std::string all_names(name_bytes.begin(), name_bytes.end());
  std::string_view names = all_names;

  DiscPadding padding(
      PaddingSeed(std::span(header).first<kPaddingSeedBytes>()));
  using Contents = std::vector<std::unique_ptr<const Bytes>>;
  std::map<std::string, Contents> kinds;
  std::map<uint64_t, uint64_t> claimed;
  ASSIGN_OR_RETURN(std::vector<Extent> programs, FindPrograms(image, header));
  for (const Extent &program : programs) {
    if (program.size == 0 || !Claim(claimed, program)) continue;
    ASSIGN_OR_RETURN(kinds["program"].emplace_back(),
                     Slice(image, program.begin, program.size));
  }
  for (uint64_t i = 1; i < entries; ++i) {
    std::span<const uint8_t> entry =
        table.subspan(i * kEntryBytes, kEntryBytes);
    if (entry[0] != 0) continue;  // A directory.
    uint32_t name_at = NumberAt(entry, 0);
    uint64_t begin = NumberAt(entry, 4);
    uint64_t size = NumberAt(entry, 8);
    if (name_at > names.size() || begin > image.size() ||
        size > image.size() - begin) {
      return absl::InvalidArgumentError("a file is not on the disc");
    }
    Extent extent = {.begin = begin, .size = size};
    if (size == 0 || !Claim(claimed, extent)) continue;
    ASSIGN_OR_RETURN(bool is_padding, IsPadding(image, padding, extent));
    if (is_padding) continue;
    std::string_view name = names.substr(name_at);
    ASSIGN_OR_RETURN(
        kinds[KindOf(name.substr(0, name.find('\0')))].emplace_back(),
        Slice(image, begin, size));
  }

  std::vector<FilesOfAKind> sorted;
  for (auto &[name, contents] : kinds) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> all,
                     Join(std::move(contents)));
    uint64_t size = all->size();
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> sample,
                     SampleOf(std::move(all), sample_size));
    sorted.push_back({.kind = name, .size = size, .sample = std::move(sample)});
  }
  absl::c_stable_sort(sorted, [](const FilesOfAKind &a, const FilesOfAKind &b) {
    return a.size > b.size;
  });
  return sorted;
}

}  // namespace refold
