// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar3_files.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "refold/testonly/rar3_encoder.h"

namespace refold {
namespace {

// Text, runs of a byte, noise, calls, and pieces of what came before, which
// often lie a multiple of 16 away: the format has a short form for that.
std::string Contents(std::mt19937 &random, size_t size,
                     const std::string &before) {
  std::string bytes;
  while (bytes.size() < size) {
    switch (random() % 6) {
      case 0:
        for (int i = 0; i < 40; ++i)
          absl::StrAppend(&bytes, random() % 50, " ");
        break;
      case 1:
        bytes.append(1 + random() % 600, static_cast<char>(random()));
        break;
      case 2:
        for (int i = 0; i < 60; ++i) {
          bytes.push_back(static_cast<char>(random()));
        }
        break;
      case 3:
        for (int i = 0; i < 20; ++i) {
          absl::StrAppend(&bytes, random() % 2 == 0 ? "\xE8" : "\xE9",
                          std::string(1, static_cast<char>(random())),
                          std::string(1, static_cast<char>(random())),
                          std::string(2, random() % 2 == 0 ? '\0' : '\xFF'));
        }
        break;
      default: {
        const std::string &from =
            before.empty() || random() % 2 == 0 ? bytes : before;
        if (from.empty()) break;
        for (int i = 0; i < 20; ++i) {
          bytes.append((16 - bytes.size() % 16) % 16, '.');
          size_t begin = random() % from.size() / 16 * 16;
          std::string piece = from.substr(begin, 3 + random() % 100);
          bytes += piece;
        }
        break;
      }
    }
  }
  bytes.resize(size);
  return bytes;
}

}  // namespace

std::vector<Rar3File> RandomRar3Files(uint32_t seed) {
  std::mt19937 random(seed);
  Rar3Encoder encoder(seed);
  std::vector<Rar3File> files;
  bool is_long = seed % 10 == 9;
  std::string before;
  for (size_t i = 0; i < 1 + seed % 4; ++i) {
    Rar3File file = {
        .contents = {}, .packed = {}, .solid = i > 0 && random() % 4 > 0};
    encoder.Begin(file.solid);
    if (!file.solid) before.clear();
    size_t blocks = is_long ? 12 : random() % 8 + 1;
    for (size_t j = 0; j < blocks; ++j) {
      size_t size = random() % (is_long ? 900'000 : 60'000);
      std::string contents = Contents(random, size, before);
      before += contents;
      Rar3Block block = {.contents = contents,
                         .ppmd = random() % 2 == 0,
                         .keep_model = random() % 2 == 0};
      if (random() % 3 == 0) {
        block.filter = kRar3Filters.at(random() % kRar3Filters.size());
        block.lead = random() % 3 == 0 ? 0 : random() % (size + 1);
        // More than that is not for one of RAR's filters. 7-Zip takes as many.
        bool in_place = block.filter == Rar3Filter::kE8 ||
                        block.filter == Rar3Filter::kE8E9 ||
                        block.filter == Rar3Filter::kItanium;
        const size_t kMostFiltered = in_place ? 240'000 : 120'000;
        block.lead = std::max(block.lead, size - std::min(size, kMostFiltered));
        block.number = 6 + random() % 50;
        if (block.filter == Rar3Filter::kRgb) {
          block.number *= 3;
          // 7-Zip takes none for less than a line.
          if (block.number > size - block.lead) block.filter.reset();
        }
      }
      encoder.Add(block);
      file.contents += contents;
    }
    file.packed = encoder.End();
    files.push_back(std::move(file));
  }
  return files;
}

}  // namespace refold
