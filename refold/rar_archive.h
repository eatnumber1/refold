// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the headers of a rar archive, in one file or in several volumes. The
// form is that of RARLAB's technote.txt for RAR 5, and for RAR 1.5 to 4 that
// which libarchive reads.
#ifndef REFOLD_RAR_ARCHIVE_H_
#define REFOLD_RAR_ARCHIVE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/core/bytes.h"

namespace refold {

struct RarMember {
  uint64_t packed_size = 0;
  uint64_t unpacked_size = 0;
  std::optional<uint32_t> crc32;
  // With slashes. One that RAR 4 also has in Unicode is the other form here.
  std::string name;
  // From 0, stored, to 5.
  int method = 0;
  // Of the unpacker that it needs: 15, 20, 29, 50 or 70.
  int version = 0;
  uint64_t dictionary = 0;
  bool directory = false;
  // Whether unpacked_size is not known.
  bool unknown_size = false;
  bool encrypted = false;
  // Whether it needs the dictionary of the member before it.
  bool solid = false;
  bool split_before = false;
  bool split_after = false;
  // A symbolic link, whose contents are its target. Not known of RAR 5.
  bool link = false;
  // Where its packed bytes are, and the header before them.
  struct Part {
    size_t volume = 0;
    uint64_t header = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
  };
  std::vector<Part> parts;
};

struct RarArchive {
  // 4 for all before RAR 5.
  int format = 0;
  // Whether it is one of several files, and if so, which: from 0.
  bool is_volume = false;
  bool is_first_volume = false;
  std::optional<uint64_t> volume_number;
  bool more_volumes = false;
  bool solid = false;
  bool locked = false;
  bool has_recovery_record = false;
  // A member that is split over volumes is one here.
  std::vector<RarMember> members;
  // Times are those that are finer than DOS has them.
  ArchiveFacts facts;
  uint64_t packed_bytes = 0;
  // Whether it has metadata of itself, such as the name it was made with.
  bool has_metadata = false;
  // Where unpacking can begin: at the first volume, and at each that no member
  // goes on into and whose first member needs none before it. libarchive does
  // not always find the way from one to the next.
  struct Run {
    size_t volume = 0;
    // The first member that begins there.
    size_t member = 0;
  };
  std::vector<Run> runs = {Run()};
  // One for each volume: where the archive's own header ends.
  std::vector<uint64_t> header_ends;
};

// Whether it says that a file is no rar archive that can be read, and not that
// reading failed.
bool IsOfUnreadableRar(const absl::Status &status);

// What is in `file` alone. kPermissionDenied if its headers are
// encrypted, kInvalidArgument if it is not a rar archive.
absl::StatusOr<RarArchive> ReadRarVolume(const Bytes &file);
absl::StatusOr<RarArchive> ReadRarVolume(const bedrock::FileDescriptor &file);

// The archive that the volumes, in their order, make together. A volume that
// does not follow the one before it is kDataLoss, or kNotFound if one is
// missing between them. The first may be a later one of the archive.
absl::StatusOr<RarArchive> ReadRarArchive(
    std::span<const Bytes *absl_nonnull const> volumes);
absl::StatusOr<RarArchive> ReadRarArchive(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes);

// The order of the volumes of one archive, as far as they tell it, by their
// indexes.
absl::StatusOr<std::vector<size_t>> OrderOfRarVolumes(
    std::span<const Bytes *absl_nonnull const> volumes);
// Brings them into it.
absl::Status OrderRarVolumes(
    std::vector<const bedrock::FileDescriptor *absl_nonnull> &volumes);

}  // namespace refold

#endif  // REFOLD_RAR_ARCHIVE_H_
