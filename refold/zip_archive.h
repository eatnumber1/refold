// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the directory of a zip archive: its members, and where their packed
// bytes lie in the file (PKWARE's APPNOTE.TXT).
#ifndef REFOLD_ZIP_ARCHIVE_H_
#define REFOLD_ZIP_ARCHIVE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/core/bytes.h"

namespace refold {

// What a program wrote into the comment about how it made the archive.
enum class ZipMark : uint8_t {
  kNone,
  // TorrentZip: any program makes the same archive of the same files.
  kTorrentZip,
  // The same mark, but the directory is not the one that it was made for.
  kStaleTorrentZip,
  // The like of TorrentZip with zstd, by RomVault.
  kZstdTorrentZip,
};

std::string_view ZipMarkName(ZipMark mark);

struct ZipMember {
  uint16_t made_by = 0;
  uint16_t version_needed = 0;
  uint16_t flags = 0;
  // zip's own number.
  uint16_t method = 0;
  uint32_t crc32 = 0;
  uint64_t packed_size = 0;
  uint64_t unpacked_size = 0;
  uint32_t attributes = 0;
  // The ids of the first fields after its name, in their order.
  std::vector<uint16_t> extra_fields;
  bool zip64 = false;
  bool directory = false;
  // The last characters of its name, as Member has them.
  std::string name_end;
  uint64_t volume_set = 0;
  // Where its local header begins in the file, and where what comes after the
  // member does: the next local header, or the directory.
  uint64_t begin = 0;
  uint64_t end = 0;

  bool is_encrypted() const { return (flags & 1) != 0; }
};

struct ZipArchive {
  // In the order in which they lie in the file.
  std::vector<ZipMember> members;
  // The rest of the file, before packed_begin and from packed_end on, is not of
  // any member. The times are those that are finer than zip's own of 1980.
  ArchiveFacts facts;
  uint64_t packed_bytes = 0;
  bool zip64 = false;
  ZipMark mark = ZipMark::kNone;
  uint64_t comment_bytes = 0;
};

// kInvalidArgument if it is not a zip archive.
absl::StatusOr<ZipArchive> ReadZipArchive(const Bytes &file);
absl::StatusOr<ZipArchive> ReadZipArchive(const bedrock::FileDescriptor &file);

// What only the header in front of a member says.
struct ZipLocalHeader {
  // The whole name, as it stands there.
  std::string name;
  // The one coder that makes the member.
  Block block;
  std::vector<uint16_t> extra_fields;
  // Whether its flags, method and name's length are those of the directory.
  bool matches_directory = false;
  // Where the packed bytes begin; for LZMA, after its own small header.
  uint64_t packed_begin = 0;
};

absl::StatusOr<ZipLocalHeader> ReadLocalHeader(const Bytes &file,
                                               const ZipMember &member);
absl::StatusOr<ZipLocalHeader> ReadLocalHeader(
    const bedrock::FileDescriptor &file, const ZipMember &member);

}  // namespace refold

#endif  // REFOLD_ZIP_ARCHIVE_H_
