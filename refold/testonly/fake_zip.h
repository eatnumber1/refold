// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes zip archives for tests, with whatever a program may write into one.
#ifndef REFOLD_TESTONLY_FAKE_ZIP_H_
#define REFOLD_TESTONLY_FAKE_ZIP_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"

namespace refold {

// `data` as a raw Deflate stream made by zlib.
std::string ZlibDeflate(std::string_view data, int level, int memory = 8,
                        int strategy = 0);

struct FakeZipMember {
  std::string name = {};
  std::string contents = {};
  // zlib's; nullopt stores the contents.
  std::optional<int> level = 6;
  uint16_t flags = 0;
  // The bytes of its extra fields, in the directory and in front of it.
  std::string extra = {};
  std::string local_extra = {};
  uint32_t attributes = 0;
  // Writes its sizes and CRC-32 behind it, and not in front.
  bool descriptor = false;
  // Writes the numbers of the directory in a zip64 field.
  bool zip64 = false;
  // Take the place of what is right.
  std::optional<uint16_t> method = {};
  std::optional<uint32_t> crc32 = {};
  std::optional<uint64_t> offset = {};
};

struct FakeZip {
  std::vector<FakeZipMember> members = {};
  std::string comment = {};
  // Adds the zip64 end records.
  bool zip64 = false;
  // Makes the comment that TorrentZip does.
  bool torrentzip = false;
  uint16_t disk = 0;

  std::string Bytes() const;
};

// `value` as `size` little-endian bytes.
std::string LittleEndian(uint64_t value, size_t size);

// A file without a name in `directory` with these bytes.
absl::StatusOr<bedrock::FileDescriptor> OpenBytes(std::string_view bytes,
                                                  std::string_view directory);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_ZIP_H_
