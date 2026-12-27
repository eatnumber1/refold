// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a file is, by its first bytes.
#ifndef REFOLD_CONTENT_TYPE_H_
#define REFOLD_CONTENT_TYPE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace refold {

struct ContentType {
  // "7z", "iso9660"; "unknown" if nothing is recognised.
  std::string_view name;
  // "archive", "disc image", "stream" (one compressed file), "audio",
  // "picture", "video", "program", "document", "text" or "other".
  std::string_view kind;
};

// The bytes of a file's front that ContentTypeOf looks at.
inline constexpr size_t kContentTypeBytes = size_t{33} * 1024;

// The type of the file that begins with `front`, which is shorter than
// kContentTypeBytes only if the file is.
ContentType ContentTypeOf(std::span<const uint8_t> front);

// The bytes of the header in front of each member of a tar archive.
inline constexpr size_t kTarHeaderBytes = 512;

// Whether the checksum in it is right.
bool IsTarHeader(std::span<const uint8_t, kTarHeaderBytes> header);

}  // namespace refold

#endif  // REFOLD_CONTENT_TYPE_H_
