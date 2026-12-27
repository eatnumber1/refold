// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_gamecube.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "refold/gamecube_padding.h"

namespace refold {
namespace {

constexpr size_t kLoaderAt = 0x2440;
constexpr size_t kLoaderBytes = 0x1800;
constexpr size_t kTrailerBytes = 0x300;
constexpr size_t kProgramAt = 0x8000;
constexpr size_t kProgramBytes = 0x9000;
constexpr size_t kSecondSectionBytes = 0x1000;
constexpr size_t kTableAt = 0x14000;

void PutNumber(std::string &image, size_t at, size_t number) {
  for (size_t i = 4; i > 0; --i) {
    image[at + i - 1] = static_cast<char>(number & 0xFF);
    number >>= 8;
  }
}

std::string Words(size_t size, uint32_t seed) {
  constexpr std::array<std::string_view, 8> kWords = {
      "polygon ", "texture ", "player ", "matrix ",
      "sound ",   "level ",   "\0\0\1",  "door "};
  std::mt19937 random(seed);
  std::string text;
  while (text.size() < size) text += kWords[random() % kWords.size()];
  text.resize(size);
  return text;
}

std::string Noise(size_t size, uint32_t seed) {
  std::mt19937 random(seed);
  std::string noise(size, '\0');
  for (char &byte : noise) byte = static_cast<char>(random() & 0xFF);
  return noise;
}

}  // namespace

std::string MakeGameCube(const FakeGameCube &disc) {
  std::string image(disc.size, '\0');
  // Which bytes something is in.
  std::vector<bool> used(disc.size, false);
  auto put = [&](size_t at, std::string_view content) {
    image.replace(at, content.size(), content);
    std::fill_n(used.begin() + static_cast<std::ptrdiff_t>(at), content.size(),
                true);
  };

  // The headers.
  put(0, std::string(kLoaderAt, '\0'));
  image.replace(0, disc.id.size(), disc.id);
  image[6] = static_cast<char>(disc.number);
  PutNumber(image, 0x1C, 0xC2339F3D);
  image.replace(0x20, 9, "Fake game");
  PutNumber(image, 0x420, kProgramAt);
  PutNumber(image, 0x424, kTableAt);

  put(kLoaderAt, absl::StrCat(std::string(0x20, '\0'),
                              Words(kLoaderBytes + kTrailerBytes, 1)));
  PutNumber(image, kLoaderAt + 0x14, kLoaderBytes);
  PutNumber(image, kLoaderAt + 0x18, kTrailerBytes);

  // The program: its first section and its last one.
  put(kProgramAt, absl::StrCat(std::string(0x100, '\0'),
                               Words(kProgramBytes + kSecondSectionBytes, 2)));
  PutNumber(image, kProgramAt, 0x100);
  PutNumber(image, kProgramAt + 0x90, kProgramBytes);
  PutNumber(image, kProgramAt + 17 * 4, 0x100 + kProgramBytes);
  PutNumber(image, kProgramAt + 0x90 + 17 * 4, kSecondSectionBytes);

  // The table: the root, a directory, and the files in it.
  size_t entries = disc.files.size() + 2;
  std::string names("data\0", 5);
  std::vector<size_t> name_at;
  for (size_t i = 0; i < disc.files.size(); ++i) {
    name_at.push_back(names.size());
    absl::StrAppend(&names, "file", i, std::string_view("\0", 1));
  }
  put(kTableAt, absl::StrCat(std::string(entries * 12, '\0'), names));
  PutNumber(image, 0x428, entries * 12 + names.size());
  image[kTableAt] = 1;
  PutNumber(image, kTableAt + 8, entries);
  image[kTableAt + 12] = 1;
  PutNumber(image, kTableAt + 20, entries);

  std::vector<size_t> order(disc.files.size());
  std::iota(order.begin(), order.end(), size_t{0});
  if (disc.is_backwards) std::ranges::reverse(order);
  size_t at = kTableAt + entries * 12 + names.size();
  // Up to a multiple of 4 and 28 more, as NKit expects them after each file.
  auto put_zeros = [&](size_t end) {
    size_t zeros_end = (end + 3) / 4 * 4 + 28;
    if (disc.gap >= zeros_end - end && zeros_end <= disc.size) {
      put(end, std::string(zeros_end - end, '\0'));
    }
  };
  for (size_t file : order) {
    put_zeros(at);
    at = (at + disc.gap + 3) / 4 * 4;
    if (disc.padding_file != file) put(at, disc.files[file]);
    size_t entry = kTableAt + 12 * (file + 2);
    PutNumber(image, entry, name_at[file]);
    PutNumber(image, entry + 4, at);
    PutNumber(image, entry + 8, disc.files[file].size());
    at += disc.files[file].size();
  }

  put_zeros(at);

  // The padding, which overwrites nothing.
  uint32_t seed =
      PaddingSeed(bedrock::BlobOf(image).first<kPaddingSeedBytes>());
  std::array<uint8_t, kPaddingStretch> padding;
  for (size_t begin = 0; begin < disc.size; begin += kPaddingStretch) {
    size_t end = std::min(disc.size, begin + kPaddingStretch);
    bool is_free = true;
    for (size_t i = begin; i < end; ++i) is_free = is_free && !used[i];
    if (is_free && disc.gaps == FakeGameCube::Gaps::kWiped) continue;
    MakePadding(seed, static_cast<uint32_t>(begin / kPaddingStretch), padding);
    for (size_t i = begin; i < end; ++i) {
      if (!used[i]) image[i] = static_cast<char>(padding[i - begin]);
    }
  }
  return image;
}

std::vector<std::string> MakeGameFiles(size_t count, size_t size) {
  std::vector<std::string> files;
  for (uint32_t i = 0; i < count; ++i) {
    files.push_back(i % 2 == 0 ? Words(size + i * 7, i + 10)
                               : Noise(size + i * 7, i + 10));
  }
  return files;
}

}  // namespace refold
