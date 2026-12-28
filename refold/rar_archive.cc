// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar_archive.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_set.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/fields.h"
#include "refold/file_bytes.h"
#include "refold/member_name.h"

namespace refold {
namespace {

constexpr std::array<uint8_t, 7> kSignature4 = {'R', 'a', 'r', '!', 0x1A, 7, 0};
constexpr std::array<uint8_t, 8> kSignature5 = {'R',  'a', 'r', '!',
                                                0x1A, 7,   1,   0};
constexpr size_t kMostMembers = 1'000'000;
// Most headers are shorter, and what is read beyond one is read again.
constexpr uint64_t kFirstRead = 512;
// If headers follow each other closely, so much is read at once.
constexpr uint64_t kMostRead = 64 * 1024;
// A member has about one more, such as one for its owner. A file could be made
// of nothing but empty ones.
constexpr size_t kMostBlocks = 4 * kMostMembers;
constexpr uint64_t kMostHeader5 = uint64_t{2} << 20;

class Reader {
 public:
  explicit Reader(const Bytes &file) : file_(file), size_(file.size()) {}

  absl::StatusOr<RarArchive> Read() {
    ASSIGN_OR_RETURN(std::vector<uint8_t> start,
                     ReadAt(file_, 0, std::min<uint64_t>(size_, 8)));
    std::span<const uint8_t> front = start;
    if (front.size() == 8 && absl::c_equal(front, kSignature5)) {
      archive_.format = 5;
      offset_ = 8;
      RETURN_IF_ERROR(ReadBlocks5());
    } else if (front.size() >= 7 &&
               absl::c_equal(front.first(7), kSignature4)) {
      archive_.format = 4;
      offset_ = 7;
      RETURN_IF_ERROR(ReadBlocks4());
    } else {
      return absl::InvalidArgumentError("Not a rar archive");
    }
    return std::move(archive_);
  }

 private:
  // The `size` bytes at offset_, or an error. They stay until the next call.
  absl::StatusOr<std::span<const uint8_t>> Header(uint64_t size) {
    if (size > size_ - offset_) return Cut();
    bool is_near = offset_ - window_begin_ <= window_.size();
    if (!is_near || window_.size() - (offset_ - window_begin_) < size) {
      read_size_ = is_near ? std::min(2 * read_size_, kMostRead) : kFirstRead;
      ASSIGN_OR_RETURN(window_, ReadAt(file_, offset_,
                                       std::min(std::max(size, read_size_),
                                                size_ - offset_)));
      window_begin_ = offset_;
    }
    return std::span<const uint8_t>(window_).subspan(offset_ - window_begin_,
                                                     size);
  }
  // As many as a header's start may take.
  absl::StatusOr<std::span<const uint8_t>> Start() {
    if (++blocks_ > kMostBlocks) {
      return absl::UnimplementedError("A rar archive has too many blocks");
    }
    constexpr uint64_t kLongestStart = 16;
    return Header(std::min(kLongestStart, size_ - offset_));
  }
  static absl::Status Cut() {
    return absl::DataLossError("A rar archive is cut");
  }
  static absl::Status Damaged() {
    return absl::DataLossError("A header of a rar archive is damaged");
  }

  // Goes on behind a header and its data.
  absl::Status Skip(uint64_t header, uint64_t data) {
    if (header > size_ - offset_ || data > size_ - offset_ - header) {
      return Cut();
    }
    offset_ += header + data;
    return absl::OkStatus();
  }

  absl::Status Add(RarMember member, std::span<const uint8_t> name_bytes,
                   bool modification_time, bool creation_time,
                   uint64_t attributes) {
    if (archive_.members.size() == kMostMembers) {
      return absl::UnimplementedError("More than a million members");
    }
    std::u16string name(name_bytes.begin(), name_bytes.end());
    // RAR 5 has slashes, and those before it backslashes.
    if (archive_.format == 4) absl::c_replace(name, u'\\', u'/');
    member.name.assign(name_bytes.begin(), name_bytes.end());
    if (archive_.format == 4) absl::c_replace(member.name, '\\', '/');
    archive_.packed_bytes += member.packed_size;
    // The part in an earlier volume was counted there.
    if (!member.split_before) {
      ArchiveFacts &facts = archive_.facts;
      ++facts.files;
      if (member.directory) {
        ++facts.directories;
      } else if (member.unpacked_size == 0) {
        ++facts.empty_files;
      }
      if (modification_time) ++facts.with_modification_time;
      if (creation_time) ++facts.with_creation_time;
      if (attributes != 0) ++facts.with_attributes;
      if (IsUnsafeName(name)) ++facts.unsafe_names;
      if (!names_.insert(absl::HashOf(name)).second) ++facts.duplicate_names;
    }
    archive_.members.push_back(std::move(member));
    return absl::OkStatus();
  }

  // The last member's data, which are behind its header of this size.
  void AddPart(uint64_t header_size) {
    RarMember &member = archive_.members.back();
    member.parts.push_back({.header = offset_,
                            .offset = offset_ + header_size,
                            .size = member.packed_size});
  }

  absl::Status ReadBlocks4() {
    constexpr uint64_t kShortest = 7;
    while (offset_ < size_) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> bytes, Start());
      if (bytes.size() < kShortest) return Cut();
      Fields fields(bytes);
      fields.U16();
      uint8_t type = fields.U8();
      uint16_t flags = fields.U16();
      uint16_t header_size = fields.U16();
      if (header_size < kShortest) return Damaged();
      ASSIGN_OR_RETURN(bytes, Header(header_size));
      fields = Fields(bytes);
      fields.Take(kShortest);
      uint64_t data = 0;
      switch (type) {
        case 0x73:  // the archive's own
          RETURN_IF_ERROR(ReadMain4(flags));
          break;
        case 0x74:  // a file
          if (archive_.header_ends.empty()) return Damaged();
          RETURN_IF_ERROR(ReadFile4(fields, flags, data));
          break;
        case 0x7A: {  // a service, such as a comment, with the form of a file
          data = fields.U32();
          fields.Take(21);
          if ((flags & 0x100) != 0) data |= uint64_t{fields.U32()} << 32;
          break;
        }
        case 0x7B:  // the end
          archive_.more_volumes = (flags & 1) != 0;
          if ((flags & 2) != 0) fields.U32();
          if ((flags & 8) != 0) archive_.volume_number = fields.U16();
          return EndVolume4();
        default:
          if ((flags & 0x8000) != 0) data = fields.U32();
          break;
      }
      if (fields.is_short()) return Damaged();
      if (type == 0x74) AddPart(header_size);
      RETURN_IF_ERROR(Skip(header_size, data));
      if (type == 0x73 && archive_.header_ends.empty()) {
        archive_.header_ends = {offset_};
      }
    }
    // Old versions write no end.
    return EndVolume4();
  }

  absl::Status ReadMain4(uint16_t flags) {
    if ((flags & 0x80) != 0) return EncryptedHeaders();
    archive_.is_volume = (flags & 1) != 0;
    archive_.locked = (flags & 4) != 0;
    archive_.solid = (flags & 8) != 0;
    archive_.has_recovery_record = (flags & 0x40) != 0;
    archive_.is_first_volume = (flags & 0x100) != 0;
    return absl::OkStatus();
  }

  absl::Status EndVolume4() {
    if (archive_.header_ends.empty()) return Damaged();
    if (archive_.volume_number.has_value()) {
      archive_.is_first_volume = *archive_.volume_number == 0;
    }
    if (archive_.members.empty()) return absl::OkStatus();
    // RAR 2 does not mark the first volume.
    if (archive_.members.front().version < 29 &&
        !archive_.members.front().split_before) {
      archive_.is_first_volume = true;
    }
    if (archive_.members.back().split_after) archive_.more_volumes = true;
    return absl::OkStatus();
  }

  absl::Status ReadFile4(Fields &fields, uint16_t flags, uint64_t &data) {
    constexpr uint16_t kDirectory = 0xE0;
    RarMember member;
    member.packed_size = fields.U32();
    member.unpacked_size = fields.U32();
    uint8_t system = fields.U8();
    member.crc32 = fields.U32();
    fields.U32();
    member.version = fields.U8();
    member.method = fields.U8() - '0';
    uint16_t name_size = fields.U16();
    uint32_t attributes = fields.U32();
    if ((flags & 0x100) != 0) {
      member.packed_size |= uint64_t{fields.U32()} << 32;
      member.unpacked_size |= uint64_t{fields.U32()} << 32;
    }
    std::span<const uint8_t> name = fields.Take(name_size);
    // Behind a zero there is a second form of the name, for Unicode.
    if ((flags & 0x200) != 0) {
      name = name.first(static_cast<size_t>(
          std::distance(name.begin(), absl::c_find(name, uint8_t{0}))));
    }
    member.split_before = (flags & 1) != 0;
    member.split_after = (flags & 2) != 0;
    member.encrypted = (flags & 4) != 0;
    member.solid = (flags & 0x10) != 0;
    member.directory = (flags & kDirectory) == kDirectory;
    if (!member.directory) {
      member.dictionary = uint64_t{64 * 1024} << (flags >> 5 & 7);
    }
    constexpr uint8_t kUnix = 3;
    constexpr uint32_t kTypeMask = 0170000;
    constexpr uint32_t kLink = 0120000;
    member.link = system == kUnix && (attributes & kTypeMask) == kLink;
    data = member.packed_size;
    return Add(std::move(member), name, (flags & 0x1000) != 0, false,
               attributes);
  }

  absl::Status ReadBlocks5() {
    bool first = true;
    while (offset_ < size_) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> bytes, Start());
      Fields fields(bytes);
      fields.U32();
      uint64_t header_size = fields.Variable();
      uint64_t before = bytes.size() - fields.size();
      if (fields.is_short() || header_size == 0) return Damaged();
      if (header_size > kMostHeader5) return Damaged();
      ASSIGN_OR_RETURN(bytes, Header(before + header_size));
      fields = Fields(bytes.subspan(before));
      uint64_t type = fields.Variable();
      uint64_t flags = fields.Variable();
      uint64_t extra_size = (flags & 1) != 0 ? fields.Variable() : 0;
      uint64_t data = (flags & 2) != 0 ? fields.Variable() : 0;
      if (extra_size > header_size) return Damaged();
      std::span<const uint8_t> extra = bytes.last(extra_size);
      if (first && type != 1 && type != 4) return Damaged();
      first = false;
      if (type == 1) {
        uint64_t archive_flags = fields.Variable();
        archive_.is_volume = (archive_flags & 1) != 0;
        if ((archive_flags & 2) != 0) {
          archive_.volume_number = fields.Variable();
        } else if (archive_.is_volume) {
          archive_.volume_number = 0;
        }
        archive_.is_first_volume =
            archive_.is_volume && *archive_.volume_number == 0;
        archive_.solid = (archive_flags & 4) != 0;
        archive_.has_recovery_record = (archive_flags & 8) != 0;
        archive_.locked = (archive_flags & 16) != 0;
        RETURN_IF_ERROR(ReadMainExtra(extra));
      } else if (type == 2) {
        RETURN_IF_ERROR(ReadFile5(fields, flags, data, extra));
      } else if (type == 4) {
        return EncryptedHeaders();
      } else if (type == 5) {
        archive_.more_volumes = (fields.Variable() & 1) != 0;
        return absl::OkStatus();
      }
      if (fields.is_short()) return Damaged();
      if (type == 2) AddPart(before + header_size);
      RETURN_IF_ERROR(Skip(before + header_size, data));
      if (type == 1 && archive_.header_ends.empty()) {
        archive_.header_ends = {offset_};
      }
    }
    return Cut();
  }

  absl::Status ReadMainExtra(std::span<const uint8_t> extra) {
    constexpr uint64_t kMetadata = 2;
    Fields records(extra);
    while (records.size() > 0) {
      Fields record(records.Take(static_cast<size_t>(records.Variable())));
      if (records.is_short()) return Damaged();
      if (record.Variable() == kMetadata) archive_.has_metadata = true;
    }
    return absl::OkStatus();
  }

  absl::Status ReadFile5(Fields &fields, uint64_t block_flags, uint64_t data,
                         std::span<const uint8_t> extra) {
    RarMember member;
    member.packed_size = data;
    member.split_before = (block_flags & 8) != 0;
    member.split_after = (block_flags & 16) != 0;
    uint64_t flags = fields.Variable();
    member.directory = (flags & 1) != 0;
    member.unpacked_size = fields.Variable();
    uint64_t attributes = fields.Variable();
    bool modification_time = (flags & 2) != 0;
    member.unknown_size = (flags & 8) != 0;
    if (modification_time) fields.U32();
    if ((flags & 4) != 0) member.crc32 = fields.U32();
    uint64_t compression = fields.Variable();
    fields.Variable();
    std::span<const uint8_t> name =
        fields.Take(static_cast<size_t>(fields.Variable()));
    // The second version, of RAR 7, has longer dictionaries, and some between
    // two powers of two.
    bool version7 = (compression & 0x3F) != 0;
    member.version = version7 ? 70 : 50;
    member.solid = (compression & 0x40) != 0;
    member.method = static_cast<int>(compression >> 7 & 7);
    if (!member.directory) {
      uint64_t power = compression >> 10 & (version7 ? 0x1F : 0xF);
      member.dictionary = uint64_t{128 * 1024} << power;
      if (version7) {
        member.dictionary += member.dictionary / 32 * (compression >> 15 & 31);
      }
    }
    bool creation_time = false;
    Fields records(extra);
    while (records.size() > 0) {
      std::span<const uint8_t> bytes =
          records.Take(static_cast<size_t>(records.Variable()));
      if (records.is_short()) return Damaged();
      Fields record(bytes);
      switch (record.Variable()) {
        case 1:
          member.encrypted = true;
          break;
        case 3: {
          uint64_t times = record.Variable();
          modification_time = modification_time || (times & 2) != 0;
          creation_time = (times & 4) != 0;
          break;
        }
        default:
          break;
      }
    }
    return Add(std::move(member), name, modification_time, creation_time,
               attributes);
  }

  static absl::Status EncryptedHeaders() {
    return absl::PermissionDeniedError("The headers are encrypted");
  }

  const Bytes &file_;
  uint64_t size_;
  uint64_t offset_ = 0;
  // What was read last, and from where.
  std::vector<uint8_t> window_;
  uint64_t window_begin_ = 0;
  uint64_t read_size_ = kFirstRead;
  size_t blocks_ = 0;
  RarArchive archive_;
  absl::flat_hash_set<size_t> names_;
};

// The files as objects, which must not outlive them.
class BorrowedFiles {
 public:
  absl::Status Add(const bedrock::FileDescriptor &file) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
    pointers_.push_back(bytes.get());
    owned_.push_back(std::move(bytes));
    return absl::OkStatus();
  }
  std::span<const Bytes *absl_nonnull const> volumes() const {
    return pointers_;
  }

 private:
  std::vector<std::unique_ptr<const Bytes>> owned_;
  std::vector<const Bytes *absl_nonnull> pointers_;
};

}  // namespace

bool IsOfUnreadableRar(const absl::Status &status) {
  return absl::IsInvalidArgument(status) || absl::IsDataLoss(status) ||
         absl::IsPermissionDenied(status) || absl::IsUnimplemented(status);
}

absl::StatusOr<RarArchive> ReadRarVolume(const Bytes &file) {
  return Reader(file).Read();
}

absl::StatusOr<RarArchive> ReadRarVolume(const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadRarVolume(*bytes);
}

absl::StatusOr<RarArchive> ReadRarArchive(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes) {
  BorrowedFiles files;
  for (const bedrock::FileDescriptor *volume : volumes) {
    RETURN_IF_ERROR(files.Add(*volume));
  }
  return ReadRarArchive(files.volumes());
}

absl::StatusOr<RarArchive> ReadRarArchive(
    std::span<const Bytes *absl_nonnull const> volumes) {
  if (volumes.empty()) return absl::InvalidArgumentError("No volume");
  ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*volumes.front()));
  uint64_t number = archive.volume_number.value_or(0);
  for (size_t i = 1; i < volumes.size(); ++i) {
    ASSIGN_OR_RETURN(RarArchive next, ReadRarVolume(*volumes[i]));
    ++number;
    for (RarMember &member : next.members) {
      for (RarMember::Part &part : member.parts) part.volume = i;
    }
    if (archive.more_volumes && next.volume_number.value_or(number) > number) {
      return absl::NotFoundError("A volume between two others is missing");
    }
    bool follows = archive.more_volumes && next.is_volume &&
                   next.format == archive.format &&
                   next.volume_number.value_or(number) == number &&
                   (archive.members.empty() || next.members.empty() ||
                    archive.members.back().split_after ==
                        next.members.front().split_before) &&
                   archive.members.size() + next.members.size() <= kMostMembers;
    if (!follows) {
      return absl::DataLossError("A volume does not follow the one before it");
    }
    archive.more_volumes = next.more_volumes;
    absl::c_copy(next.header_ends, std::back_inserter(archive.header_ends));
    archive.packed_bytes += next.packed_bytes;
    archive.has_metadata = archive.has_metadata || next.has_metadata;
    if ((archive.members.empty() || !archive.members.back().split_after) &&
        (next.members.empty() || !next.members.front().solid)) {
      archive.runs.push_back({.volume = i, .member = archive.members.size()});
    }
    std::span<RarMember> rest = next.members;
    if (!rest.empty() && rest.front().split_before) {
      if (archive.members.empty()) {
        return absl::DataLossError("A member has no beginning");
      }
      // The last part has the CRC-32 of the whole, and any other its own.
      RarMember &member = archive.members.back();
      member.packed_size += rest.front().packed_size;
      absl::c_copy(rest.front().parts, std::back_inserter(member.parts));
      member.crc32 = rest.front().crc32;
      member.split_after = rest.front().split_after;
      rest = rest.subspan(1);
    }
    std::ranges::move(rest, std::back_inserter(archive.members));
    ArchiveFacts &facts = archive.facts;
    facts.files += next.facts.files;
    facts.directories += next.facts.directories;
    facts.empty_files += next.facts.empty_files;
    facts.with_modification_time += next.facts.with_modification_time;
    facts.with_creation_time += next.facts.with_creation_time;
    facts.with_attributes += next.facts.with_attributes;
    facts.unsafe_names += next.facts.unsafe_names;
    facts.duplicate_names += next.facts.duplicate_names;
  }
  return archive;
}

absl::StatusOr<std::vector<size_t>> OrderOfRarVolumes(
    std::span<const Bytes *absl_nonnull const> volumes) {
  // The first, whatever its number, and then by the numbers. Volumes of old
  // versions have none, and stay as they came. Of others only the last can have
  // none, if RAR was told to leave out the archive's end.
  std::vector<std::pair<bool, uint64_t>> keys;
  std::vector<size_t> order;
  for (const Bytes *volume : volumes) {
    ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*volume));
    order.push_back(keys.size());
    keys.emplace_back(
        !archive.is_first_volume,
        archive.volume_number.value_or(std::numeric_limits<uint64_t>::max()));
  }
  std::ranges::stable_sort(order, {}, [&](size_t i) { return keys[i]; });
  return order;
}

absl::Status OrderRarVolumes(
    std::vector<const bedrock::FileDescriptor *absl_nonnull> &volumes) {
  BorrowedFiles files;
  for (const bedrock::FileDescriptor *volume : volumes) {
    RETURN_IF_ERROR(files.Add(*volume));
  }
  ASSIGN_OR_RETURN(std::vector<size_t> order,
                   OrderOfRarVolumes(files.volumes()));
  std::vector<const bedrock::FileDescriptor *absl_nonnull> ordered;
  for (size_t i : order) ordered.push_back(volumes[i]);
  volumes = std::move(ordered);
  return absl::OkStatus();
}

}  // namespace refold
