// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zip_members.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/fields.h"
#include "refold/zip_archive.h"

namespace refold {
namespace {

constexpr uint32_t kLocalSignature = 0x04034b50;
constexpr uint64_t kLocalBytes = 30;

struct Header {
  FoundZipMember member;
  // Whether `size` is what the header says, and not only a limit.
  bool has_size = false;
};

// The header at `offset`, whose signature is there. nullopt if it is none after
// all.
absl::StatusOr<std::optional<Header>> ReadHeader(const Bytes &file,
                                                 uint64_t offset) {
  if (!InRange(file.size(), offset, kLocalBytes)) return std::nullopt;
  ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                   ReadAt(file, offset, kLocalBytes));
  Fields fields(bytes);
  fields.Take(4);
  // The version of the format that it takes, times 10, and in the other byte a
  // system. There is none after 6.3.
  uint8_t version = fields.U8();
  fields.Take(1);
  uint16_t flags = fields.U16();
  Header header;
  header.member.method = fields.U16();
  // The time and the CRC-32.
  fields.Take(8);
  uint32_t packed_size = fields.U32();
  fields.Take(4);
  uint16_t name_size = fields.U16();
  uint16_t extra_size = fields.U16();
  // The last number of a method is that of AE-x encryption.
  if (version > 63 || header.member.method > 99 || name_size == 0) {
    return std::nullopt;
  }
  header.member.is_encrypted = (flags & 1) != 0;
  header.member.offset =
      offset + kLocalBytes + name_size + uint64_t{extra_size};
  if (header.member.offset > file.size()) return std::nullopt;
  ASSIGN_OR_RETURN(std::vector<uint8_t> name,
                   ReadAt(file, offset + kLocalBytes, name_size));
  header.member.name = std::string(name.begin(), name.end());
  header.member.size = file.size() - header.member.offset;
  // It stands behind the member (bit 3), or in a zip64 field.
  bool is_elsewhere = (flags & 8) != 0 || packed_size == UINT32_MAX;
  if (!is_elsewhere && packed_size <= header.member.size) {
    header.has_size = true;
    header.member.size = packed_size;
  }
  return header;
}

// Looks for the signatures of local headers, from the front to the back.
class SignatureFinder {
 public:
  explicit SignatureFinder(const Bytes &file) : file_(file) {}

  // Where the first one from `offset` on is, or the end of the file. `offset`
  // is not less than what the call before gave.
  absl::StatusOr<uint64_t> Next(uint64_t offset) {
    constexpr std::array<uint8_t, 4> kSignature = {'P', 'K', 3, 4};
    constexpr uint64_t kStep = uint64_t{1} << 20;
    while (InRange(file_.size(), offset, kSignature.size())) {
      // What was read before may have it.
      if (!InRange(room_.size(), offset - begin_, kSignature.size())) {
        room_.resize(std::min(kStep, file_.size() - offset));
        begin_ = offset;
        RETURN_IF_ERROR(file_.ReadAt(offset, room_));
      }
      std::span<const uint8_t> left =
          std::span<const uint8_t>(room_).subspan(offset - begin_);
      auto found = std::ranges::search(left, kSignature);
      if (!found.empty()) {
        return offset + static_cast<uint64_t>(found.begin() - left.begin());
      }
      // One may lie across the end.
      offset += left.size() - (kSignature.size() - 1);
    }
    return file_.size();
  }

 private:
  const Bytes &file_;
  // The bytes from begin_ on.
  std::vector<uint8_t> room_;
  uint64_t begin_ = 0;
};

// Whether what follows a member is of a zip archive, or nothing.
absl::StatusOr<bool> IsEndOfMember(const Bytes &file, uint64_t offset) {
  if (offset == file.size()) return true;
  if (!InRange(file.size(), offset, 2)) return false;
  ASSIGN_OR_RETURN(std::vector<uint8_t> bytes, ReadAt(file, offset, 2));
  return bytes[0] == 'P' && bytes[1] == 'K';
}

absl::StatusOr<std::vector<FoundZipMember>> FindByHeaders(const Bytes &file) {
  std::vector<FoundZipMember> members;
  SignatureFinder signatures(file);
  ASSIGN_OR_RETURN(uint64_t offset, signatures.Next(0));
  while (offset < file.size()) {
    ASSIGN_OR_RETURN(std::optional<Header> header, ReadHeader(file, offset));
    if (!header.has_value()) {
      ASSIGN_OR_RETURN(offset, signatures.Next(offset + 1));
      continue;
    }
    FoundZipMember &member = header->member;
    bool ends_there = false;
    if (header->has_size) {
      ASSIGN_OR_RETURN(ends_there,
                       IsEndOfMember(file, member.offset + member.size));
    }
    // A member whose size is right is passed over: a stored one may be a zip
    // archive itself.
    ASSIGN_OR_RETURN(offset,
                     signatures.Next(ends_there ? member.offset + member.size
                                                : member.offset));
    member.size = std::min(member.size, offset - member.offset);
    members.push_back(std::move(member));
  }
  return members;
}

}  // namespace

absl::StatusOr<FoundZipMembers> FindZipMembers(const Bytes &file) {
  FoundZipMembers found;
  absl::StatusOr<ZipArchive> archive = ReadZipArchive(file);
  if (archive.ok()) {
    found.has_directory = true;
    for (const ZipMember &member : archive->members) {
      absl::StatusOr<ZipLocalHeader> header = ReadLocalHeader(file, member);
      // One without a header, or whose bytes are not where they should be.
      if (absl::IsDataLoss(header.status())) continue;
      RETURN_IF_ERROR(header.status());
      found.members.push_back({.name = std::move(header->name),
                               .method = member.method,
                               .is_encrypted = member.is_encrypted(),
                               .offset = header->packed_begin,
                               .size = header->block.packed_size});
    }
    return found;
  }
  // The bytes could not be read, and not: they are no directory.
  if (!absl::IsInvalidArgument(archive.status()) &&
      !absl::IsDataLoss(archive.status()) &&
      !absl::IsUnimplemented(archive.status())) {
    return archive.status();
  }
  constexpr uint64_t kSignatureBytes = 4;
  if (file.size() < kSignatureBytes) return archive.status();
  ASSIGN_OR_RETURN(std::vector<uint8_t> begin,
                   ReadAt(file, 0, kSignatureBytes));
  // Without an end record only a file that begins as a zip archive is one.
  if (absl::IsInvalidArgument(archive.status()) &&
      Fields(begin).U32() != kLocalSignature) {
    return archive.status();
  }
  ASSIGN_OR_RETURN(found.members, FindByHeaders(file));
  return found;
}

}  // namespace refold
