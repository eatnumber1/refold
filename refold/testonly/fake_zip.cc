// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_zip.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/sdk.h"
#include "zlib.h"

namespace refold {
namespace {

uint32_t Crc32Of(std::string_view data) {
  Crc32 crc32;
  crc32.Update(bedrock::BlobOf(data));
  return crc32.value();
}

}  // namespace

std::string LittleEndian(uint64_t value, size_t size) {
  std::string bytes;
  for (size_t i = 0; i < size; ++i) {
    bytes.push_back(static_cast<char>(value >> (8 * i) & 0xFF));
  }
  return bytes;
}

std::string ZlibDeflate(std::string_view data, int level, int memory,
                        int strategy) {
  z_stream stream{};
  CHECK_EQ(
      deflateInit2(&stream, level, Z_DEFLATED, -MAX_WBITS, memory, strategy),
      Z_OK);
  std::string packed(deflateBound(&stream, static_cast<uLong>(data.size())),
                     '\0');
  // zlib does not write to its input, but does not say so in the type.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): see above.
  stream.next_in = const_cast<Bytef *>(bedrock::BlobOf(data).data());
  stream.avail_in = static_cast<uInt>(data.size());
  stream.next_out = reinterpret_cast<Bytef *>(packed.data());
  stream.avail_out = static_cast<uInt>(packed.size());
  CHECK_EQ(deflate(&stream, Z_FINISH), Z_STREAM_END);
  packed.resize(stream.total_out);
  deflateEnd(&stream);
  return packed;
}

std::string FakeZip::Bytes() const {
  constexpr uint64_t kIn64 = 0xFFFFFFFF;
  std::string bytes;
  std::string directory;
  for (const FakeZipMember &member : members) {
    std::string packed = member.level.has_value()
                             ? ZlibDeflate(member.contents, *member.level)
                             : member.contents;
    uint64_t method = member.method.value_or(member.level.has_value() ? 8 : 0);
    uint64_t crc32 = member.crc32.value_or(Crc32Of(member.contents));
    uint64_t offset = member.offset.value_or(bytes.size());
    uint64_t flags = member.flags | (member.descriptor ? 8U : 0U);
    std::string sizes =
        absl::StrCat(LittleEndian(crc32, 4), LittleEndian(packed.size(), 4),
                     LittleEndian(member.contents.size(), 4));
    // The version needed, the flags, the method and the time.
    std::string begin =
        absl::StrCat(LittleEndian(20, 2), LittleEndian(flags, 2),
                     LittleEndian(method, 2), LittleEndian(0x21'0000, 4));
    absl::StrAppend(&bytes, "PK\x03\x04", begin,
                    member.descriptor ? std::string(12, '\0') : sizes,
                    LittleEndian(member.name.size(), 2),
                    LittleEndian(member.local_extra.size(), 2), member.name,
                    member.local_extra, packed);
    if (member.descriptor) absl::StrAppend(&bytes, "PK\x07\x08", sizes);

    std::string extra = member.extra;
    if (member.zip64) {
      absl::StrAppend(&extra, LittleEndian(1, 2), LittleEndian(24, 2),
                      LittleEndian(member.contents.size(), 8),
                      LittleEndian(packed.size(), 8), LittleEndian(offset, 8));
      sizes = absl::StrCat(LittleEndian(crc32, 4), LittleEndian(kIn64, 4),
                           LittleEndian(kIn64, 4));
      offset = kIn64;
    }
    absl::StrAppend(&directory, "PK\x01\x02", LittleEndian(0x0314, 2), begin,
                    sizes, LittleEndian(member.name.size(), 2),
                    LittleEndian(extra.size(), 2), std::string(6, '\0'),
                    LittleEndian(member.attributes, 4), LittleEndian(offset, 4),
                    member.name, extra);
  }
  uint64_t directory_offset = bytes.size();
  absl::StrAppend(&bytes, directory);
  uint64_t count = members.size();
  if (zip64) {
    uint64_t end64 = bytes.size();
    absl::StrAppend(&bytes, "PK\x06\x06", LittleEndian(44, 8),
                    LittleEndian(45, 2), LittleEndian(45, 2),
                    std::string(8, '\0'), LittleEndian(count, 8),
                    LittleEndian(count, 8), LittleEndian(directory.size(), 8),
                    LittleEndian(directory_offset, 8));
    absl::StrAppend(&bytes, "PK\x06\x07", std::string(4, '\0'),
                    LittleEndian(end64, 8), LittleEndian(1, 4));
    count = 0xFFFF;
    directory_offset = kIn64;
  }
  std::string text =
      torrentzip ? absl::StrFormat("TORRENTZIPPED-%08X", Crc32Of(directory))
                 : comment;
  absl::StrAppend(
      &bytes, "PK\x05\x06", LittleEndian(disk, 2), LittleEndian(disk, 2),
      LittleEndian(count, 2), LittleEndian(count, 2),
      LittleEndian(zip64 ? kIn64 : directory.size(), 4),
      LittleEndian(directory_offset, 4), LittleEndian(text.size(), 2), text);
  return bytes;
}

absl::StatusOr<bedrock::FileDescriptor> OpenBytes(std::string_view bytes,
                                                  std::string_view directory) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                             O_TMPFILE | O_RDWR, 0600));
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::write(file, bytes.data(),
                                                            bytes.size()));
    bytes.remove_prefix(count);
  }
  return file;
}

}  // namespace refold
