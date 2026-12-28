// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/rar_bit_writer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/log/absl_check.h"

namespace refold {
namespace {

constexpr size_t kLongestCode = 15;

}  // namespace

RarBitWriter::RarBitWriter(uint32_t seed, size_t codes, size_t window)
    : codes_(codes), window_(window), state_(seed) {}

uint32_t RarBitWriter::Random(uint32_t below) {
  // Knuth's linear congruential generator.
  state_ = state_ * 1'664'525 + 1'013'904'223;
  return (state_ >> 8) % below;
}

void RarBitWriter::Bits(uint32_t value, uint32_t count) {
  for (; count > 0; --count) {
    if (bit_count_ % 8 == 0) packed_.push_back('\0');
    if ((value >> (count - 1) & 1) != 0) {
      packed_.back() |= static_cast<char>(0x80 >> bit_count_ % 8);
    }
    ++bit_count_;
  }
}

void RarBitWriter::SkipToByte() { bit_count_ = 0; }

size_t RarBitWriter::LengthAt(size_t place, size_t distance,
                              size_t most) const {
  if (distance == 0 || distance > place || distance > window_) return 0;
  size_t length = 0;
  most = std::min(most, history_.size() - place);
  while (length < most &&
         history_[place + length] == history_[place + length - distance]) {
    ++length;
  }
  return length;
}

RarBitWriter::Match RarBitWriter::Find(size_t place, size_t longest) {
  if (place + 3 > history_.size()) return {};
  uint32_t key = uint32_t{ByteAt(place)} << 16 |
                 uint32_t{ByteAt(place + 1)} << 8 | ByteAt(place + 2);
  auto [found, is_new] = places_.try_emplace(key, place);
  if (is_new) return {};
  Match match = {.distance = place - found->second};
  match.length = LengthAt(place, match.distance, longest);
  // At times, an old place stays.
  if (Random(4) > 0) found->second = place;
  return match;
}

RarBitWriter::Code RarBitWriter::RandomCode(const std::vector<bool> &used) {
  auto count = static_cast<size_t>(std::ranges::count(used, true));
  Code code = {.lengths = std::vector<uint8_t>(used.size()),
               .words = std::vector<uint32_t>(used.size())};
  if (count == 0) return code;
  // Leaves of a tree, of which one is split until there are enough.
  std::vector<uint8_t> leaves = {count == 1 ? uint8_t{1} : uint8_t{0}};
  while (leaves.size() < count) {
    uint8_t &leaf = leaves[Random(static_cast<uint32_t>(leaves.size()))];
    if (leaf == kLongestCode) continue;
    ++leaf;
    leaves.push_back(leaf);
  }
  size_t next = 0;
  for (size_t i = 0; i < used.size(); ++i) {
    if (used[i]) code.lengths[i] = leaves[next++];
  }
  uint32_t word = 0;
  for (size_t length = 1; length <= kLongestCode; ++length) {
    word <<= 1;
    for (size_t i = 0; i < used.size(); ++i) {
      if (code.lengths[i] == length) code.words[i] = word++;
    }
  }
  return code;
}

void RarBitWriter::WriteLengths(const std::vector<uint8_t> &lengths,
                                const std::vector<uint8_t> &before) {
  // The symbols of the code for the lengths, each with what follows it.
  std::vector<Item> table;
  for (size_t i = 0; i < lengths.size();) {
    auto same = static_cast<size_t>(
        std::ranges::find_if(std::span(lengths).subspan(i),
                             [&](uint8_t one) { return one != lengths[i]; }) -
        std::span(lengths).subspan(i).begin());
    bool repeats = i > 0 && lengths[i] == lengths[i - 1];
    if (same >= 3 && (repeats || lengths[i] == 0)) {
      size_t count = std::min(same, size_t{138});
      uint32_t few = count < 11 ? 0 : 1;
      table.push_back({.code = 0, .value = (repeats ? 16U : 18U) + few});
      table.push_back(
          {.value = static_cast<uint32_t>(count) - (few == 0 ? 3U : 11U),
           .bits = few == 0 ? 3U : 7U});
      i += count;
    } else {
      uint32_t old = i < before.size() ? before[i] : 0;
      table.push_back({.code = 0, .value = (lengths[i] - old) & 0xF});
      ++i;
    }
  }
  std::vector<bool> used(20);
  for (const Item &item : table) {
    if (item.code == 0) used[item.value] = true;
  }
  Code code = RandomCode(used);

  for (size_t i = 0; i < code.lengths.size();) {
    size_t zeros = 0;
    while (i + zeros < code.lengths.size() && code.lengths[i + zeros] == 0) {
      ++zeros;
    }
    if (zeros >= 3) {
      Bits(0xF, 4);
      Bits(static_cast<uint32_t>(std::min(zeros, size_t{17}) - 2), 4);
      i += std::min(zeros, size_t{17});
      continue;
    }
    Bits(code.lengths[i], 4);
    if (code.lengths[i] == 0xF) Bits(0, 4);
    ++i;
  }
  for (const Item &item : table) {
    if (item.code == 0) {
      Bits(code.words[item.value], code.lengths[item.value]);
    } else {
      Bits(item.value, item.bits);
    }
  }
}

void RarBitWriter::WriteItems(const std::vector<Item> &items) {
  for (const Item &item : items) {
    if (item.code == Item::kBits) {
      Bits(item.value, item.bits);
    } else {
      const Code &code = codes_[item.code];
      ABSL_CHECK_GT(code.lengths[item.value], 0);
      Bits(code.words[item.value], code.lengths[item.value]);
    }
  }
}

}  // namespace refold
