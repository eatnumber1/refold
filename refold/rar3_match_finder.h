// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the matches that a packer for RAR 3 or 4 could have taken.
//
// What it finds is part of the form in which choices are stored
// (rar3_chunk_coder.h): any change to it makes another version of that.
#ifndef REFOLD_RAR3_MATCH_FINDER_H_
#define REFOLD_RAR3_MATCH_FINDER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace refold {

class Rar3MatchFinder {
 public:
  struct Match {
    uint32_t length = 0;
    uint32_t distance = 0;
  };

  // `bytes`, fewer than 2^24, must outlive it.
  explicit Rar3MatchFinder(std::span<const uint8_t> bytes);

  // Fills `matches` for the bytes at `place`, which must not be before that of
  // the call before: longer ones are farther away, and each is the nearest of
  // its length that was seen. They begin at `first` or behind it, within the
  // window, and have at least 3 bytes, which end at `end` at the latest.
  void Find(size_t place, size_t first, size_t end,
            std::vector<Match> &matches);

  // How far away the same two bytes were last, if within the distance of a
  // short match; else 0. It must be the place of the last Find.
  uint32_t ShortDistance(size_t place, size_t first, size_t end) const;

 private:
  // How many bytes the matches of each chain have in common.
  static constexpr std::array<uint32_t, 6> kLevels = {3, 4, 5, 7, 12, 32};
  // For the bytes at a place, by level, where the last ones with the same hash
  // are, with some more bits of that (rar3_match_finder.cc).
  using Links = std::array<uint32_t, kLevels.size()>;

  void Link();

  std::span<const uint8_t> bytes_;
  std::vector<Links> links_;
  // Where each two bytes were last, before `paired_`.
  std::vector<uint32_t> pairs_;
  size_t paired_ = 0;
};

// How many bytes from `place` on are the same as those `distance` before them,
// up to `end`.
uint32_t Rar3MatchLength(std::span<const uint8_t> bytes, size_t place,
                         size_t end, uint32_t distance);

}  // namespace refold

#endif  // REFOLD_RAR3_MATCH_FINDER_H_
