// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_code_lengths.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <queue>
#include <span>
#include <tuple>
#include <vector>

#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"

namespace refold {
namespace {

// The symbols of the code for lengths: 16 repeats the last one and 18 is for
// zeros. The one after each says a longer run in more bits.
constexpr uint8_t kRepeatFew = 16;
constexpr uint8_t kZerosFew = 18;
constexpr size_t kFewest = 3;
constexpr size_t kManyFrom = 11;
constexpr size_t kMost = kManyFrom + 127;

uint32_t BitsBehind(uint8_t symbol) {
  if (symbol < kRepeatFew) return 0;
  return symbol % 2 == 0 ? 3 : 7;
}

}  // namespace

void Rar3HuffmanLengths(std::span<const uint32_t> counts, uint32_t order,
                        uint32_t longest, std::span<uint8_t> lengths) {
  std::ranges::fill(lengths, uint8_t{0});
  // How often a node's symbols come, its place among those with as many, and
  // the node. The symbols are the first nodes.
  using Node = std::tuple<uint64_t, int64_t, size_t>;
  std::priority_queue<Node, std::vector<Node>, std::greater<>> nodes;
  for (size_t i = 0; i < counts.size(); ++i) {
    if (counts[i] == 0) continue;
    auto place = static_cast<int64_t>(i);
    nodes.push({counts[i], (order & 1) != 0 ? -place : place, i});
  }
  if (nodes.size() == 1) {
    lengths[std::get<2>(nodes.top())] = 1;
    return;
  }
  std::vector<size_t> parents(2 * counts.size());
  size_t next = counts.size();
  while (nodes.size() > 1) {
    auto [count, place, node] = nodes.top();
    nodes.pop();
    auto [other_count, other_place, other] = nodes.top();
    nodes.pop();
    parents[node] = parents[other] = next;
    // Behind all the symbols, or before them.
    auto joined = static_cast<int64_t>(next + counts.size());
    nodes.push(
        {count + other_count, (order & 2) != 0 ? -joined : joined, next});
    ++next;
  }
  // A parent comes after its children.
  std::vector<uint32_t> depths(next);
  for (size_t node = next; node > 0; --node) {
    size_t i = node - 1;
    if (i + 1 < next && (i >= counts.size() || counts[i] != 0)) {
      depths[i] = depths[parents[i]] + 1;
    }
    if (i < counts.size() && counts[i] != 0) {
      lengths[i] = static_cast<uint8_t>(std::min(depths[i], longest));
    }
  }
}

std::vector<Rar3LengthRun> Rar3LengthRuns(const Rar3Lengths &lengths,
                                          const Rar3Lengths &last, bool keep) {
  std::vector<Rar3LengthRun> runs;
  size_t i = 0;
  auto add = [&](size_t count, uint8_t few) {
    bool is_many = count >= kManyFrom;
    runs.push_back({.symbol = static_cast<uint8_t>(few + (is_many ? 1 : 0)),
                    .more = static_cast<uint8_t>(
                        count - (is_many ? kManyFrom : kFewest))});
    i += count;
  };
  auto count_of = [&](uint8_t length) {
    size_t count = 0;
    while (count < kMost && i + count < lengths.size() &&
           lengths[i + count] == length) {
      ++count;
    }
    return count;
  };
  while (i < lengths.size()) {
    size_t zeros = count_of(0);
    if (zeros >= kFewest) {
      add(zeros, kZerosFew);
      continue;
    }
    size_t repeats = i == 0 ? 0 : count_of(lengths[i - 1]);
    if (repeats >= kFewest) {
      add(repeats, kRepeatFew);
      continue;
    }
    uint8_t before = keep ? last[i] : uint8_t{0};
    runs.push_back(
        {.symbol = static_cast<uint8_t>((lengths[i] - before) & 0xF)});
    ++i;
  }
  return runs;
}

bool SpellRar3Lengths(bool keep, const Rar3RunCode &code,
                      std::span<const Rar3LengthRun> runs,
                      std::vector<Rar3Bits> &spelling) {
  constexpr uint32_t kLengthBits = 4;
  constexpr uint8_t kZeros = 15;
  spelling.clear();
  spelling.push_back({.value = keep ? 1U : 0U, .count = 1});
  for (size_t i = 0; i < code.size();) {
    size_t zeros = 0;
    while (i + zeros < code.size() && code[i + zeros] == 0) ++zeros;
    if (zeros >= kFewest) {
      zeros = std::min<size_t>(zeros, kZeros + 2);
      spelling.push_back({.value = kZeros, .count = kLengthBits});
      spelling.push_back(
          {.value = static_cast<uint32_t>(zeros - 2), .count = kLengthBits});
      i += zeros;
      continue;
    }
    spelling.push_back({.value = code[i], .count = kLengthBits});
    if (code[i] == kZeros)
      spelling.push_back({.value = 0, .count = kLengthBits});
    ++i;
  }

  std::array<Rar3Bits, kRar3CodeLengthSymbols> words = {};
  uint32_t next = 0;
  for (uint32_t length = 1; length <= kRar3LongestCode; ++length) {
    next <<= 1;
    for (size_t i = 0; i < code.size(); ++i) {
      if (code[i] == length) words[i] = {.value = next++, .count = length};
    }
    if (next > 1U << length) return false;
  }
  for (Rar3LengthRun run : runs) {
    if (words[run.symbol].count == 0) return false;
    spelling.push_back(words[run.symbol]);
    uint32_t bits = BitsBehind(run.symbol);
    if (bits != 0) spelling.push_back({.value = run.more, .count = bits});
  }
  return true;
}

}  // namespace refold
