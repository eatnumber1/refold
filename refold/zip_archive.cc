// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zip_archive.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/member_name.h"
#include "refold/sdk.h"

namespace refold {
namespace {

constexpr uint32_t kLocalSignature = 0x04034B50;
constexpr uint32_t kDirectorySignature = 0x02014B50;
constexpr uint32_t kEndSignature = 0x06054B50;
constexpr uint32_t kEnd64Signature = 0x06064B50;
constexpr uint32_t kLocatorSignature = 0x07064B50;
constexpr size_t kLocalBytes = 30;
constexpr size_t kDirectoryBytes = 46;
constexpr size_t kEndBytes = 22;
constexpr size_t kEnd64Bytes = 56;
constexpr size_t kLocatorBytes = 20;
// The length of a comment has 16 bits.
constexpr uint64_t kMostTail = kEndBytes + 0xFFFF;
// An entry takes more memory than it does in the file.
constexpr uint64_t kMostDirectory = uint64_t{256} << 20;
constexpr size_t kMostMembers = 1'000'000;
// How many extra fields of a member are recorded: programs write a few.
constexpr size_t kMostExtraFields = 16;
// A field with this value has the true one in the zip64 field.
constexpr uint32_t kIn64 = 0xFFFFFFFF;

// Takes little-endian numbers from the front of bytes. Past their end it gives
// zeros, and says so.
class Fields {
 public:
  explicit Fields(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  uint16_t U16() { return static_cast<uint16_t>(Number(2)); }
  uint32_t U32() { return static_cast<uint32_t>(Number(4)); }
  uint64_t U64() { return Number(8); }
  std::span<const uint8_t> Take(size_t count) {
    if (count > bytes_.size()) {
      is_short_ = true;
      count = 0;
    }
    std::span<const uint8_t> taken = bytes_.first(count);
    bytes_ = bytes_.subspan(count);
    return taken;
  }

  size_t size() const { return bytes_.size(); }
  bool is_short() const { return is_short_; }

 private:
  uint64_t Number(size_t count) {
    uint64_t value = 0;
    std::span<const uint8_t> bytes = Take(count);
    for (size_t i = bytes.size(); i > 0; --i) value = value << 8 | bytes[i - 1];
    return value;
  }

  std::span<const uint8_t> bytes_;
  bool is_short_ = false;
};

absl::StatusOr<std::vector<uint8_t>> ReadAt(const bedrock::FileDescriptor &file,
                                            uint64_t offset, uint64_t size) {
  std::vector<uint8_t> bytes(size);
  FileSource source(file, offset, size);
  RETURN_IF_ERROR(ReadUpTo(source, bytes).status());
  return bytes;
}

// The end record, and where the directory is by it.
struct End {
  uint64_t entries = 0;
  uint64_t directory_size = 0;
  // As the archive counts, from where its first byte was when it was made.
  uint64_t directory_offset = 0;
  // Where the directory ends in the file.
  uint64_t directory_end = 0;
  bool zip64 = false;
  std::string comment;
};

absl::StatusOr<End> ReadEnd(const bedrock::FileDescriptor &file,
                            uint64_t file_size) {
  uint64_t tail_size = std::min(file_size, kMostTail);
  ASSIGN_OR_RETURN(std::vector<uint8_t> tail,
                   ReadAt(file, file_size - tail_size, tail_size));
  // The last one whose comment is not longer than the file.
  std::optional<size_t> found;
  for (size_t at = tail.size() < kEndBytes ? 0 : tail.size() - kEndBytes + 1;
       at > 0 && !found.has_value(); --at) {
    Fields fields(std::span(tail).subspan(at - 1));
    if (fields.U32() != kEndSignature) continue;
    fields.Take(16);
    if (fields.U16() <= fields.size()) found = at - 1;
  }
  if (!found.has_value()) {
    return absl::InvalidArgumentError("No end record of a zip archive");
  }
  End end;
  uint64_t end_offset = file_size - tail_size + *found;
  end.directory_end = end_offset;
  Fields fields(std::span(tail).subspan(*found + 4));
  uint16_t disk = fields.U16();
  uint16_t directory_disk = fields.U16();
  uint16_t disk_entries = fields.U16();
  end.entries = fields.U16();
  end.directory_size = fields.U32();
  end.directory_offset = fields.U32();
  std::span<const uint8_t> comment = fields.Take(fields.U16());
  end.comment = std::string(comment.begin(), comment.end());

  if (end_offset >= kLocatorBytes) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadAt(file, end_offset - kLocatorBytes, kLocatorBytes));
    Fields locator(bytes);
    if (locator.U32() == kLocatorSignature) {
      end.zip64 = true;
      // Its place is just before, as nothing writes the field that may make it
      // longer. The offset in the locator is wrong if there is something in
      // front of the archive.
      if (end_offset < kLocatorBytes + kEnd64Bytes) {
        return absl::DataLossError("No zip64 end record");
      }
      end.directory_end = end_offset - kLocatorBytes - kEnd64Bytes;
      ASSIGN_OR_RETURN(bytes, ReadAt(file, end.directory_end, kEnd64Bytes));
      Fields end64(bytes);
      if (end64.U32() != kEnd64Signature) {
        return absl::DataLossError("No zip64 end record");
      }
      end64.Take(12);
      disk = static_cast<uint16_t>(end64.U32());
      directory_disk = static_cast<uint16_t>(end64.U32());
      end64.U64();
      end.entries = end64.U64();
      end.directory_size = end64.U64();
      end.directory_offset = end64.U64();
      disk_entries = static_cast<uint16_t>(end.entries);
    }
  }
  if (disk != 0 || directory_disk != 0 ||
      disk_entries != static_cast<uint16_t>(end.entries)) {
    return absl::UnimplementedError("The archive has several volumes");
  }
  if (end.directory_size > end.directory_end ||
      end.directory_offset > end.directory_end - end.directory_size) {
    return absl::DataLossError("The directory is not in the file");
  }
  if (end.directory_size > kMostDirectory) {
    return absl::UnimplementedError("The directory is longer than 256 MiB");
  }
  return end;
}

void AddExtraField(std::vector<uint16_t> &ids, uint16_t id) {
  if (ids.size() < kMostExtraFields) ids.push_back(id);
}

// Calls on_field with the id and the bytes of each extra field.
template <typename OnField>
void ForEachExtraField(std::span<const uint8_t> extra, OnField on_field) {
  Fields fields(extra);
  while (true) {
    uint16_t id = fields.U16();
    uint16_t size = fields.U16();
    std::span<const uint8_t> bytes = fields.Take(size);
    if (fields.is_short()) return;
    on_field(id, bytes);
  }
}

std::u16string Widened(std::span<const uint8_t> name) {
  return std::u16string(name.begin(), name.end());
}

// Reads one entry of the directory, whose offset is still as in the archive.
ZipMember ReadEntry(Fields &fields, ArchiveFacts &facts,
                    absl::flat_hash_set<size_t> &names) {
  ZipMember member;
  member.made_by = fields.U16();
  member.version_needed = fields.U16();
  member.flags = fields.U16();
  member.method = fields.U16();
  // The time, which every member has.
  fields.Take(4);
  member.crc32 = fields.U32();
  member.packed_size = fields.U32();
  member.unpacked_size = fields.U32();
  uint16_t name_size = fields.U16();
  uint16_t extra_size = fields.U16();
  uint16_t comment_size = fields.U16();
  fields.Take(4);
  member.attributes = fields.U32();
  member.begin = fields.U32();
  std::span<const uint8_t> name_bytes = fields.Take(name_size);
  std::span<const uint8_t> extra = fields.Take(extra_size);
  fields.Take(comment_size);

  std::u16string name = Widened(name_bytes);
  member.name_end = NameEnd(name);
  member.directory = name.ends_with(u'/');
  if (IsUnsafeName(name)) ++facts.unsafe_names;
  if (!names.insert(absl::HashOf(name)).second) ++facts.duplicate_names;

  bool modification_time = false;
  bool creation_time = false;
  ForEachExtraField(extra, [&](uint16_t id, std::span<const uint8_t> bytes) {
    AddExtraField(member.extra_fields, id);
    Fields field(bytes);
    switch (id) {
      case 0x0001:  // zip64: those of the numbers that did not fit
        member.zip64 = true;
        for (uint64_t *number :
             {&member.unpacked_size, &member.packed_size, &member.begin}) {
          if (*number == kIn64) *number = field.U64();
        }
        break;
      case 0x000A:  // NTFS
        modification_time = true;
        creation_time = true;
        break;
      case 0x5455: {  // Unix times, by the bits of the first byte
        unsigned bits = bytes.empty() ? 0U : bytes[0];
        modification_time = modification_time || (bits & 1) != 0;
        creation_time = creation_time || (bits & 4) != 0;
        break;
      }
      case 0x5855:  // Unix times, the older form
        modification_time = true;
        break;
      default:
        break;
    }
  });
  ++facts.files;
  if (modification_time) ++facts.with_modification_time;
  if (creation_time) ++facts.with_creation_time;
  if (member.attributes != 0) ++facts.with_attributes;
  if (member.directory) {
    ++facts.directories;
  } else if (member.unpacked_size == 0) {
    ++facts.empty_files;
  }
  return member;
}

ZipMark MarkOf(std::string_view comment, std::span<const uint8_t> directory) {
  constexpr size_t kDigits = 8;
  ZipMark good = ZipMark::kNone;
  if (absl::ConsumePrefix(&comment, "TORRENTZIPPED-")) {
    good = ZipMark::kTorrentZip;
  } else if (absl::ConsumePrefix(&comment, "RVZSTD-")) {
    good = ZipMark::kZstdTorrentZip;
  } else {
    return ZipMark::kNone;
  }
  uint32_t marked = 0;
  Crc32 crc32;
  crc32.Update(directory);
  bool matches = comment.size() == kDigits &&
                 absl::SimpleHexAtoi(comment, &marked) &&
                 marked == crc32.value();
  return matches ? good : ZipMark::kStaleTorrentZip;
}

// 7-Zip's id for a method of zip.
Method MethodOf(uint16_t zip_method) {
  switch (zip_method) {
    case 0:
      return Method::kCopy;
    case 12:
      return Method::kBzip2;
    case 14:
      return Method::kLzma;
    default:
      return static_cast<Method>(0x40100U + zip_method);
  }
}

}  // namespace

std::string_view ZipMarkName(ZipMark mark) {
  switch (mark) {
    case ZipMark::kNone:
      return "none";
    case ZipMark::kTorrentZip:
      return "TorrentZip";
    case ZipMark::kStaleTorrentZip:
      return "TorrentZip, but changed since";
    case ZipMark::kZstdTorrentZip:
      return "TorrentZip with zstd";
  }
}

absl::StatusOr<ZipArchive> ReadZipArchive(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  ASSIGN_OR_RETURN(End end, ReadEnd(file, static_cast<uint64_t>(stat.st_size)));
  uint64_t directory_begin = end.directory_end - end.directory_size;
  ASSIGN_OR_RETURN(std::vector<uint8_t> directory,
                   ReadAt(file, directory_begin, end.directory_size));
  // What stands in front of the archive, such as a program that unpacks it.
  uint64_t base = directory_begin - end.directory_offset;

  ZipArchive archive = {.members = {},
                        .facts = {},
                        .zip64 = end.zip64,
                        .mark = MarkOf(end.comment, directory),
                        .comment_bytes = end.comment.size()};
  // Hashes, as in ReadArchive7z.
  absl::flat_hash_set<size_t> names;
  Fields fields(directory);
  while (fields.size() >= kDirectoryBytes) {
    if (archive.members.size() == kMostMembers) {
      return absl::UnimplementedError("More than a million members");
    }
    if (fields.U32() != kDirectorySignature) {
      return absl::DataLossError("The directory is damaged");
    }
    ZipMember member = ReadEntry(fields, archive.facts, names);
    // One that begins in the directory or behind it is left without a byte.
    member.begin = member.begin > end.directory_offset ? directory_begin
                                                       : base + member.begin;
    archive.packed_bytes += member.packed_size;
    archive.members.push_back(std::move(member));
  }
  // The number of entries has only 16 bits if there is no zip64 record.
  bool counted = end.zip64 ? archive.members.size() == end.entries
                           : (archive.members.size() & 0xFFFF) == end.entries;
  if (fields.is_short() || !counted) {
    return absl::DataLossError("The directory is cut");
  }
  absl::c_stable_sort(archive.members, [](const auto &a, const auto &b) {
    return a.begin < b.begin;
  });
  uint64_t next = directory_begin;
  for (size_t i = archive.members.size(); i > 0; --i) {
    archive.members[i - 1].end = next;
    next = archive.members[i - 1].begin;
  }
  archive.facts.packed_begin = next;
  archive.facts.packed_end = directory_begin;
  return archive;
}

absl::StatusOr<ZipLocalHeader> ReadLocalHeader(
    const bedrock::FileDescriptor &file, const ZipMember &member) {
  uint64_t space = member.end - member.begin;
  if (space < kLocalBytes) {
    return absl::DataLossError("There is no room for a member's header");
  }
  ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                   ReadAt(file, member.begin, kLocalBytes));
  Fields fields(bytes);
  if (fields.U32() != kLocalSignature) {
    return absl::DataLossError("A member has no header");
  }
  fields.Take(2);
  uint16_t flags = fields.U16();
  uint16_t method = fields.U16();
  // The time, the CRC-32 and the sizes, which may stand after the member.
  fields.Take(16);
  uint16_t name_size = fields.U16();
  uint16_t extra_size = fields.U16();
  space -= kLocalBytes;
  if (space < uint64_t{name_size} + extra_size ||
      space - name_size - extra_size < member.packed_size) {
    return absl::DataLossError("A member lies in the one after it");
  }
  ZipLocalHeader header;
  header.packed_begin = member.begin + kLocalBytes + name_size + extra_size;
  ASSIGN_OR_RETURN(std::vector<uint8_t> extra,
                   ReadAt(file, header.packed_begin - extra_size, extra_size));
  ForEachExtraField(extra, [&](uint16_t id, std::span<const uint8_t>) {
    AddExtraField(header.extra_fields, id);
  });
  header.matches_directory = flags == member.flags && method == member.method;

  uint64_t packed_size = member.packed_size;
  Coder coder = {.method = MethodOf(method),
                 .props = {},
                 .unpacked_size = member.unpacked_size,
                 .inputs = {0}};
  if (coder.method == Method::kCopy && !member.is_encrypted() &&
      packed_size != member.unpacked_size) {
    return absl::DataLossError("A stored member has two sizes");
  }
  if (coder.method == Method::kLzma && !member.is_encrypted()) {
    // The version of the SDK, and the length of the properties.
    constexpr size_t kLzmaBytes = 4;
    constexpr size_t kProps = 5;
    if (packed_size < kLzmaBytes + kProps) {
      return absl::DataLossError("An LZMA member is cut");
    }
    ASSIGN_OR_RETURN(std::vector<uint8_t> lzma,
                     ReadAt(file, header.packed_begin, kLzmaBytes + kProps));
    Fields lzma_fields(lzma);
    lzma_fields.Take(2);
    if (lzma_fields.U16() != kProps) {
      return absl::DataLossError("An LZMA member has no properties");
    }
    std::span<const uint8_t> props = lzma_fields.Take(kProps);
    coder.props.assign(props.begin(), props.end());
    header.packed_begin += lzma.size();
    packed_size -= lzma.size();
  }
  header.block.coders.push_back(std::move(coder));
  header.block.inputs.push_back(
      {.coder = {}, .offset = header.packed_begin, .size = packed_size});
  header.block.packed_size = packed_size;
  header.block.members.push_back({.size = member.unpacked_size,
                                  .crc32 = member.crc32,
                                  .name_end = member.name_end});
  return header;
}

}  // namespace refold
