// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/lytro.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/ten_bits.h"

namespace refold {
namespace {

using std::string_view_literals::operator""sv;

constexpr std::string_view kMagic = "\x89LFP\r\n\x1A\n"sv;
constexpr std::string_view kSectionStart = "\x89LF"sv;
// What a section begins with, and the file too: a magic number, a version, and
// the size of what follows, the higher bytes first.
constexpr uint64_t kHeaderBytes = 16;
// A section that is not empty then has a hash, in so many bytes.
constexpr uint64_t kHashBytes = 80;
// Each begins at a multiple of this.
constexpr uint64_t kAlignment = 16;
// A camera writes 12 or so, and JSON of less than 10 KB.
constexpr size_t kMostSections = 256;
constexpr uint64_t kMostText = 1 << 20;
constexpr size_t kMostNumbers = 64;
constexpr uint64_t kMostSide = 65'535;

struct Section {
  uint64_t offset = 0;
  uint64_t size = 0;
};

absl::StatusOr<std::string> TextAt(const Bytes &file, uint64_t offset,
                                   uint64_t size) {
  std::vector<uint8_t> bytes(size);
  RETURN_IF_ERROR(file.ReadAt(offset, bytes));
  return std::string(bytes.begin(), bytes.end());
}

// The sections with something in them, up to the first place where there is
// none.
absl::StatusOr<std::vector<Section>> SectionsOf(const Bytes &file) {
  std::vector<Section> sections;
  uint64_t offset = kHeaderBytes;
  for (size_t i = 0; i < kMostSections; ++i) {
    if (!InRange(file.size(), offset, kHeaderBytes)) break;
    ASSIGN_OR_RETURN(std::string header, TextAt(file, offset, kHeaderBytes));
    if (!header.starts_with(kSectionStart)) break;
    uint64_t size = 0;
    for (uint8_t byte : bedrock::BlobOf(header).subspan(12)) {
      size = size << 8 | byte;
    }
    offset += kHeaderBytes;
    if (size == 0) continue;
    offset += kHashBytes;
    if (!InRange(file.size(), offset, size)) break;
    sections.push_back({.offset = offset, .size = size});
    offset += size;
    offset += (kAlignment - offset % kAlignment) % kAlignment;
  }
  return sections;
}

// The numbers that `text`, which is JSON, has for `key`, a name in quotes.
void AddNumbers(std::string_view text, std::string_view key,
                std::vector<uint64_t> &numbers) {
  for (size_t at = text.find(key); at != std::string_view::npos;
       at = text.find(key, at + key.size())) {
    size_t begin = text.find_first_not_of(" \t\r\n:", at + key.size());
    uint64_t number = 0;
    for (; begin < text.size() && text[begin] >= '0' && text[begin] <= '9' &&
           number <= kMostSide;
         ++begin) {
      number = number * 10 + static_cast<uint64_t>(text[begin] - '0');
    }
    if (number == 0 || number > kMostSide) continue;
    if (numbers.size() == kMostNumbers) return;
    numbers.push_back(number);
  }
}

}  // namespace

absl::StatusOr<std::optional<LytroPicture>> FindLytroPicture(
    const Bytes &file) {
  if (file.size() < kHeaderBytes) return std::nullopt;
  ASSIGN_OR_RETURN(std::string magic, TextAt(file, 0, kMagic.size()));
  if (magic != kMagic) return std::nullopt;
  ASSIGN_OR_RETURN(std::vector<Section> sections, SectionsOf(file));
  std::vector<uint64_t> widths;
  std::vector<uint64_t> heights;
  for (const Section &section : sections) {
    if (section.size > kMostText) continue;
    ASSIGN_OR_RETURN(std::string text,
                     TextAt(file, section.offset, section.size));
    if (!text.starts_with('{')) continue;
    AddNumbers(text, "\"width\"", widths);
    AddNumbers(text, "\"height\"", heights);
  }
  for (const Section &section : sections) {
    for (uint64_t width : widths) {
      if (width % kTenBitSamples != 0) continue;
      for (uint64_t rows : heights) {
        if (width / kTenBitSamples * kTenBitBytes * rows != section.size) {
          continue;
        }
        return LytroPicture{.offset = section.offset,
                            .size = section.size,
                            .width = width,
                            .rows = rows};
      }
    }
  }
  return std::nullopt;
}

}  // namespace refold
