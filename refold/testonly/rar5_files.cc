// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar5_files.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "refold/testonly/rar5_encoder.h"
#include "refold/testonly/rar_contents.h"

namespace refold {
namespace {

// Calls of ARM, which begin at multiples of 4.
std::string ArmCalls(std::mt19937 &random) {
  std::string calls;
  for (int i = 0; i < 400; ++i) {
    for (int j = 0; j < 3; ++j) calls.push_back(static_cast<char>(random()));
    calls.push_back(random() % 3 == 0 ? '\xEA' : '\xEB');
  }
  return calls;
}

std::vector<Rar5Filter> Filters(std::mt19937 &random, size_t size) {
  // libarchive takes none for fewer.
  constexpr size_t kLeast = 4;
  std::vector<Rar5Filter> filters;
  size_t left = size;
  for (size_t count = random() % 4; count > 0; --count) {
    Rar5Filter filter = {
        .kind = kRar5Filters.at(random() % kRar5Filters.size()),
        .lead = random() % 2 == 0 ? 0 : random() % (left / 2 + 1),
        .channels = 1 + static_cast<uint32_t>(random() % 32)};
    left -= filter.lead;
    if (left < kLeast) break;
    filter.length = kLeast + random() % (left - kLeast + 1);
    // libarchive has them wait in the dictionary.
    filter.length = std::min(filter.length, kRar5FilesDictionary / 4);
    left -= filter.length;
    filters.push_back(filter);
  }
  return filters;
}

}  // namespace

std::vector<Rar5File> RandomRar5Files(uint32_t seed) {
  std::mt19937 random(seed);
  Rar5Encoder encoder(seed, kRar5FilesDictionary);
  std::vector<Rar5File> files;
  bool is_long = seed % 5 == 4;
  std::string before;
  for (size_t i = 0; i < 1 + seed % 4; ++i) {
    Rar5File file = {
        .contents = {}, .packed = {}, .solid = i > 0 && random() % 4 > 0};
    encoder.Begin(file.solid);
    if (!file.solid) before.clear();
    size_t blocks = is_long ? 8 : random() % 8 + 1;
    for (size_t j = 0; j < blocks; ++j) {
      size_t size = random() % (is_long ? 400'000 : 60'000);
      std::string contents = RandomRarContents(random, size, before);
      if (random() % 3 == 0) contents += ArmCalls(random);
      before += contents;
      std::vector<Rar5Filter> filters = Filters(random, contents.size());
      encoder.Add({.contents = contents, .filters = std::move(filters)});
      file.contents += contents;
    }
    file.packed = encoder.End();
    files.push_back(std::move(file));
  }
  return files;
}

}  // namespace refold
