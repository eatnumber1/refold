// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar_contents.h"

#include <cstddef>
#include <random>
#include <string>

#include "absl/strings/str_cat.h"

namespace refold {

std::string RandomRarContents(std::mt19937 &random, size_t size,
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

}  // namespace refold
