// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_rar.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "refold/sdk.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

constexpr std::string_view kSignature4("Rar!\x1A\x07\x00", 7);
constexpr std::string_view kSignature5("Rar!\x1A\x07\x01\x00", 8);

uint32_t Crc32Of(std::string_view data) {
  Crc32 crc32;
  crc32.Update(bedrock::BlobOf(data));
  return crc32.value();
}

std::string Variable(uint64_t value) {
  std::string bytes;
  while (value >= 0x80) {
    bytes.push_back(static_cast<char>((value & 0x7F) | 0x80));
    value >>= 7;
  }
  bytes.push_back(static_cast<char>(value));
  return bytes;
}

std::string Block4(uint8_t type, uint64_t flags, std::string_view fields) {
  constexpr size_t kStart = 7;
  std::string header =
      absl::StrCat(LittleEndian(type, 1), LittleEndian(flags, 2),
                   LittleEndian(kStart + fields.size(), 2), fields);
  return absl::StrCat(LittleEndian(Crc32Of(header) & 0xFFFF, 2), header);
}

std::string Block5(std::string_view fields) {
  std::string header = absl::StrCat(Variable(fields.size()), fields);
  return absl::StrCat(LittleEndian(Crc32Of(header), 4), header);
}

// A part of a member, which may be all of it.
struct Part {
  const FakeRarMember &member;
  std::string_view contents;
  bool split_before = false;
  bool split_after = false;

  uint32_t crc32() const {
    if (split_after) return Crc32Of(contents);
    return member.crc32.value_or(Crc32Of(member.contents));
  }
};

std::string File4(const Part &part) {
  const FakeRarMember &member = part.member;
  uint64_t attributes =
      member.attributes.value_or(member.directory ? 0040755 : 0100644);
  uint64_t flags = 0x8000;
  if (part.split_before) flags |= 1;
  if (part.split_after) flags |= 2;
  if (member.encrypted) flags |= 4;
  if (member.solid) flags |= 0x10;
  flags |= member.directory
               ? uint64_t{0xE0}
               : static_cast<uint64_t>(member.dictionary_bits) << 5;
  std::string name = member.name;
  std::ranges::replace(name, '/', '\\');
  constexpr int kVersion = 29;
  constexpr uint32_t kTime = 0x5A21'0000;
  return absl::StrCat(
      Block4(
          0x74, flags,
          absl::StrCat(
              LittleEndian(part.contents.size(), 4),
              LittleEndian(member.size.value_or(member.contents.size()), 4),
              // Made on Unix.
              LittleEndian(3, 1), LittleEndian(part.crc32(), 4),
              LittleEndian(kTime, 4),
              LittleEndian(static_cast<uint64_t>(
                               member.version == 0 ? kVersion : member.version),
                           1),
              LittleEndian(uint64_t{'0'} + static_cast<uint64_t>(member.method),
                           1),
              LittleEndian(name.size(), 2), LittleEndian(attributes, 4), name)),
      part.contents);
}

std::string File5(const Part &part) {
  const FakeRarMember &member = part.member;
  uint64_t attributes =
      member.attributes.value_or(member.directory ? 0040755 : 0100644);
  // The encryption's version, flags, count and random bytes, which nothing
  // here reads. Without the time, libarchive does not go on behind it.
  constexpr uint32_t kTime = 1'700'000'000;
  std::string extra;
  if (member.encrypted) {
    std::string record = absl::StrCat(Variable(1), Variable(0), Variable(0),
                                      Variable(15), std::string(32, 'x'));
    std::string time =
        absl::StrCat(Variable(3), Variable(3), LittleEndian(kTime, 4));
    extra = absl::StrCat(Variable(record.size()), record, Variable(time.size()),
                         time);
  }
  uint64_t flags = 2;
  if (!extra.empty()) flags |= 1;
  if (part.split_before) flags |= 8;
  if (part.split_after) flags |= 0x10;
  constexpr int kVersion7 = 70;
  uint64_t compression = (member.version == kVersion7 ? 1U : 0U) |
                         (member.solid ? 0x40U : 0U) |
                         static_cast<uint64_t>(member.method) << 7 |
                         static_cast<uint64_t>(member.dictionary_bits) << 10;
  return absl::StrCat(
      Block5(absl::StrCat(
          Variable(2), Variable(flags),
          extra.empty() ? "" : Variable(extra.size()),
          Variable(part.contents.size()),
          // It has a time of Unix and a CRC-32.
          Variable((member.directory ? 7U : 6U) |
                   (member.unknown_size ? 8U : 0U)),
          Variable(member.size.value_or(member.contents.size())),
          Variable(attributes), LittleEndian(kTime, 4),
          LittleEndian(part.crc32(), 4), Variable(compression),
          // Made on Unix.
          Variable(1), Variable(member.name.size()), member.name, extra)),
      part.contents);
}

}  // namespace

std::vector<std::string> FakeRar::Files(size_t contents) const {
  bool volumes = contents > 0;
  bool new_format = format == 5;
  std::vector<std::string> files;
  size_t left = 0;
  auto end = [&](bool more) {
    if (new_format) {
      files.back() += Block5(
          absl::StrCat(Variable(5), Variable(0), Variable(more ? 1 : 0)));
      return;
    }
    // With the volume's number, if it is one.
    files.back() += Block4(
        0x7B,
        uint64_t{0x4000} | (more ? 1U : 0U) | (volumes && numbered ? 8U : 0U),
        volumes && numbered ? LittleEndian(files.size() - 1, 2) : "");
  };
  auto begin = [&] {
    size_t number = files.size();
    files.emplace_back(new_format ? kSignature5 : kSignature4);
    left = contents;
    if (new_format) {
      if (encrypted_headers) files.back() += Block5(Variable(4));
      uint64_t flags = (volumes ? 1U : 0U) | (number > 0 ? 2U : 0U) |
                       (solid ? 4U : 0U) | (recovery_record ? 8U : 0U) |
                       (locked ? 16U : 0U);
      // A record of two more bytes: its kind, and that it has nothing.
      std::string extra =
          metadata ? Variable(2) + Variable(2) + Variable(0) : "";
      files.back() += Block5(
          absl::StrCat(Variable(1), Variable(metadata ? 1 : 0),
                       metadata ? Variable(extra.size()) : "", Variable(flags),
                       number > 0 ? Variable(number) : "", extra));
      return;
    }
    uint64_t flags = (volumes ? 1U : 0U) | (locked ? 4U : 0U) |
                     (solid ? 8U : 0U) | (recovery_record ? 0x40U : 0U) |
                     (encrypted_headers ? 0x80U : 0U) |
                     (volumes && numbered && number == 0 ? 0x100U : 0U);
    files.back() += Block4(0x73, flags, std::string(6, '\0'));
  };
  begin();
  for (const FakeRarMember &member : members) {
    std::string_view rest =
        member.packed.has_value() ? *member.packed : member.contents;
    bool split = member.continues;
    while (true) {
      if (volumes && left == 0) {
        end(true);
        begin();
      }
      size_t size = volumes ? std::min(left, rest.size()) : rest.size();
      Part part = {.member = member,
                   .contents = rest.substr(0, size),
                   .split_before = split,
                   .split_after = size < rest.size()};
      files.back() += new_format ? File5(part) : File4(part);
      rest.remove_prefix(size);
      left -= volumes ? size : 0;
      if (rest.empty()) break;
      split = true;
    }
  }
  end(false);
  return files;
}

}  // namespace refold
