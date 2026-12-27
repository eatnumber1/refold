// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/content_type.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/algorithm/container.h"
#include "bedrock/span_of.h"

namespace refold {
namespace {

using std::string_view_literals::operator""sv;

struct Signature {
  size_t offset;
  std::string_view bytes;
  ContentType type;
};

constexpr ContentType kUnknown = {.name = "unknown", .kind = "other"};

// The first that matches is the type.
constexpr Signature kSignatures[] = {
    {0, "7z\xBC\xAF\x27\x1C"sv, {"7z", "archive"}},
    {0, "PK\x03\x04"sv, {"zip", "archive"}},
    // A zip with no members.
    {0, "PK\x05\x06"sv, {"zip", "archive"}},
    {0, "Rar!\x1A\x07"sv, {"rar", "archive"}},
    {257, "ustar"sv, {"tar", "archive"}},
    {0, "MSCF"sv, {"cab", "archive"}},
    {2, "-lh"sv, {"lha", "archive"}},
    {0, "\x1F\x8B"sv, {"gzip", "stream"}},
    {0, "BZh"sv, {"bzip2", "stream"}},
    {0,
     "\xFD"
     "7zXZ\0"sv,
     {"xz", "stream"}},
    {0, "\x28\xB5\x2F\xFD"sv, {"zstd", "stream"}},
    // A frame that zstd passes over, which may come first.
    {1, "\x2A\x4D\x18"sv, {"zstd", "stream"}},
    {32769, "CD001"sv, {"iso9660", "disc image"}},
    // The sync bytes of a raw CD sector.
    {0,
     "\0\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\0"sv,
     {"cd sectors", "disc image"}},
    {0, "MComprHD"sv, {"chd", "disc image"}},
    {0, "CISO"sv, {"cso", "disc image"}},
    {0x1C, "\xC2\x33\x9F\x3D"sv, {"gamecube disc", "disc image"}},
    {0x18, "\x5D\x1C\x9E\xA3"sv, {"wii disc", "disc image"}},
    {0, "WBFS"sv, {"wbfs", "disc image"}},
    {0, "RVZ\x01"sv, {"rvz", "disc image"}},
    {0, "fLaC"sv, {"flac", "audio"}},
    {0, "OggS"sv, {"ogg", "audio"}},
    {0, "ID3"sv, {"mp3", "audio"}},
    {0, "\xFF\xFB"sv, {"mp3", "audio"}},
    {8, "WAVE"sv, {"wav", "audio"}},
    {0, "MAC "sv, {"ape", "audio"}},
    {0, "wvpk"sv, {"wavpack", "audio"}},
    {0, "\x89PNG\r\n\x1A\n"sv, {"png", "picture"}},
    {0, "\xFF\xD8\xFF"sv, {"jpeg", "picture"}},
    {0, "GIF8"sv, {"gif", "picture"}},
    {8, "WEBP"sv, {"webp", "picture"}},
    {0, "\x1A\x45\xDF\xA3"sv, {"matroska", "video"}},
    {4, "ftyp"sv, {"mp4", "video"}},
    {8, "AVI "sv, {"avi", "video"}},
    {0, "\0\0\x01\xBA"sv, {"mpeg", "video"}},
    {0, "\x30\x26\xB2\x75"sv, {"asf", "video"}},
    {0, "MZ"sv, {"dos or windows program", "program"}},
    {0,
     "\x7F"
     "ELF"sv,
     {"elf", "program"}},
    {0, "NES\x1A"sv, {"nes rom", "program"}},
    // The logo that a Game Boy checks a cartridge for.
    {0x104, "\xCE\xED\x66\x66\xCC\x0D\x00\x0B"sv, {"game boy rom", "program"}},
    {4,
     "\x24\xFF\xAE\x51\x69\x9A\xA2\x21"sv,
     {"game boy advance rom", "program"}},
    {0, "\x80\x37\x12\x40"sv, {"nintendo 64 rom", "program"}},
    {0x100, "SEGA"sv, {"mega drive rom", "program"}},
    {0, "%PDF"sv, {"pdf", "document"}},
    {0, "\xD0\xCF\x11\xE0"sv, {"ole document", "document"}},
};

bool IsText(std::span<const uint8_t> front) {
  return absl::c_all_of(front, [](uint8_t byte) {
    return byte >= 0x20 ? byte != 0x7F
                        : byte == '\n' || byte == '\r' || byte == '\t';
  });
}

}  // namespace

bool IsTarHeader(std::span<const uint8_t, kTarHeaderBytes> header) {
  constexpr size_t kChecksum = 148;
  constexpr size_t kChecksumBytes = 8;
  // Its own bytes count as spaces. Some old programs added up signed ones.
  int64_t sum = 0;
  int64_t signed_sum = 0;
  uint64_t expected = 0;
  int digits = 0;
  for (size_t i = 0; i < header.size(); ++i) {
    bool is_own = i >= kChecksum && i < kChecksum + kChecksumBytes;
    uint8_t byte = is_own ? uint8_t{' '} : header[i];
    sum += byte;
    signed_sum += static_cast<int8_t>(byte);
  }
  for (uint8_t byte : header.subspan<kChecksum, kChecksumBytes>()) {
    if (byte >= '0' && byte <= '7') {
      expected = expected * 8 + (byte - '0');
      ++digits;
    } else if (digits > 0 || byte != ' ') {
      break;
    }
  }
  int64_t written = static_cast<int64_t>(expected);
  // The 8 spaces alone make three digits. Fewer are chance.
  return digits >= 3 && (written == sum || written == signed_sum);
}

ContentType ContentTypeOf(std::span<const uint8_t> front) {
  // The first tars had no signature, and begin with a name, which may look like
  // that of another type.
  if (front.size() >= kTarHeaderBytes &&
      IsTarHeader(front.first<kTarHeaderBytes>())) {
    return {.name = "tar", .kind = "archive"};
  }
  for (const Signature &signature : kSignatures) {
    if (front.size() < signature.offset + signature.bytes.size()) continue;
    if (std::ranges::equal(
            front.subspan(signature.offset, signature.bytes.size()),
            bedrock::BlobOf(signature.bytes))) {
      return signature.type;
    }
  }
  if (!front.empty() && IsText(front)) return {.name = "text", .kind = "text"};
  return kUnknown;
}

}  // namespace refold
