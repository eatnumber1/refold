// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_match_finder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "refold/rar3_format.h"

namespace refold {
namespace {

constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();
constexpr uint32_t kHashBits = 22;
// A link is a place and, above it, in which more bits of the hash the bytes
// there are not the same, so that most that are others are seen to be.
constexpr uint32_t kPlaceBits = 24;
constexpr uint32_t kPlace = (1U << kPlaceBits) - 1;
// How many places of a chain are looked at.
constexpr int kDepth = 24;
constexpr uint32_t kLongest = 260;

// The first of the bytes, as the number that they are with the lowest first.
template <size_t kCount>
uint64_t Load(std::span<const uint8_t> bytes) {
  uint64_t value = 0;
  std::span<const uint8_t, kCount> all = bytes.first<kCount>();
  for (size_t i = 0; i < kCount; ++i) value |= uint64_t{all[i]} << (8 * i);
  return value;
}

uint32_t HashOf(std::span<const uint8_t> bytes) {
  constexpr uint64_t kFactor = 0x9E37'79B9'7F4A'7C15;
  uint64_t hash = 0;
  if (bytes.size() < 8) {
    // Two numbers that overlap and have all the bytes.
    hash = bytes.size() < 4 ? Load<2>(bytes) | Load<2>(bytes.last(2)) << 16
                            : Load<4>(bytes) | Load<4>(bytes.last(4)) << 32;
    hash *= kFactor;
  } else {
    for (size_t i = 0; i + 8 <= bytes.size(); i += 8) {
      hash = (hash ^ Load<8>(bytes.subspan(i))) * kFactor;
      hash ^= hash >> 29;
    }
    hash = (hash ^ Load<8>(bytes.last(8))) * kFactor;
  }
  return static_cast<uint32_t>(hash >> 32);
}

}  // namespace

uint32_t Rar3MatchLength(std::span<const uint8_t> bytes, size_t place,
                         size_t end, uint32_t distance) {
  size_t most = std::min<size_t>(end - place, kLongest);
  std::span<const uint8_t> here = bytes.subspan(place, most);
  std::span<const uint8_t> there = bytes.subspan(place - distance, most);
  size_t length = 0;
  for (; length + 8 <= most; length += 8) {
    uint64_t other =
        Load<8>(here.subspan(length)) ^ Load<8>(there.subspan(length));
    if (other != 0) {
      return static_cast<uint32_t>(length) +
             static_cast<uint32_t>(std::countr_zero(other)) / 8;
    }
  }
  while (length < most && here[length] == there[length]) ++length;
  return static_cast<uint32_t>(length);
}

Rar3MatchFinder::Rar3MatchFinder(std::span<const uint8_t> bytes)
    : bytes_(bytes), links_(bytes.size()), pairs_(size_t{1} << 16, kNone) {
  Link();
}

void Rar3MatchFinder::Link() {
  constexpr size_t kAhead = 32;
  std::vector<uint32_t> heads(size_t{1} << kHashBits);
  for (size_t level = 0; level < kLevels.size(); ++level) {
    if (bytes_.size() < kLevels[level]) break;
    std::ranges::fill(heads, kNone);
    // The hashes of the next places, whose heads are on their way.
    std::array<uint32_t, kAhead> hashes;
    size_t count = bytes_.size() - kLevels[level] + 1;
    auto look_ahead = [&](size_t place) {
      if (place >= count) return;
      uint32_t hash = HashOf(bytes_.subspan(place, kLevels[level]));
      hashes[place % kAhead] = hash;
      __builtin_prefetch(&heads[hash >> (32 - kHashBits)], 1);
    };
    for (size_t place = 0; place < kAhead; ++place) look_ahead(place);
    for (size_t place = 0; place < count; ++place) {
      uint32_t hash = hashes[place % kAhead];
      look_ahead(place + kAhead);
      uint32_t &head = heads[hash >> (32 - kHashBits)];
      links_[place][level] =
          ((head ^ hash << kPlaceBits) & ~kPlace) | (head & kPlace);
      head = hash << kPlaceBits | static_cast<uint32_t>(place);
    }
  }
}

void Rar3MatchFinder::Find(size_t place, size_t first, size_t end,
                           std::vector<Match> &matches) {
  for (; paired_ < place; ++paired_) {
    pairs_[size_t{bytes_[paired_]} << 8 | bytes_[paired_ + 1]] =
        static_cast<uint32_t>(paired_);
  }
  matches.clear();
  size_t most = std::min<size_t>(end - place, kLongest);
  size_t oldest =
      std::max<size_t>(first, place > kRar3Window ? place - kRar3Window : 0);
  for (size_t i = 0; i < kLevels.size() && kLevels[i] <= most; ++i) {
    uint32_t enough = i + 1 < kLevels.size() ? kLevels[i + 1] : kLongest;
    uint32_t best = 0;
    size_t last = place;
    // What the hash of `last` has other than that of `place`.
    uint32_t other = 0;
    for (int depth = 0; depth < kDepth; ++depth) {
      uint32_t link = links_[last][i];
      size_t next = link & kPlace;
      // None has the last number.
      if (next >= last || next < oldest) break;
      last = next;
      other ^= link & ~kPlace;
      if (other != 0) continue;
      if (best > 0 && bytes_[last + best] != bytes_[place + best]) continue;
      auto distance = static_cast<uint32_t>(place - last);
      uint32_t length = Rar3MatchLength(bytes_, place, place + most, distance);
      if (length < kLevels[i] || length <= best) continue;
      best = length;
      // The chains before this one may have found it, or a nearer one that is
      // as long.
      while (!matches.empty() && matches.back().distance >= distance &&
             matches.back().length <= length) {
        matches.pop_back();
      }
      if (matches.empty() || matches.back().length < length) {
        matches.push_back({.length = length, .distance = distance});
      }
      if (length + 1 >= enough || length == most) break;
    }
    if (best == 0) break;
  }
}

uint32_t Rar3MatchFinder::ShortDistance(size_t place, size_t first,
                                        size_t end) const {
  if (end - place < 2) return 0;
  uint32_t last = pairs_[size_t{bytes_[place]} << 8 | bytes_[place + 1]];
  if (last == kNone || last < first || place - last > kRar3ShortDistances) {
    return 0;
  }
  return static_cast<uint32_t>(place - last);
}

}  // namespace refold
