// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Slices of H.265 that no encoder would make: a side of H265Walk
// (refold/h265_slice.h) that gives random elements.
#ifndef REFOLD_TESTONLY_H265_RANDOM_ELEMENTS_H_
#define REFOLD_TESTONLY_H265_RANDOM_ELEMENTS_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <span>

#include "refold/h265_headers.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"

namespace refold {

// Gives a walk the elements of `trees` trees: any that a decoder takes,
// wherever they stand. If they are wild, also those that the walk takes but a
// decoder may not, such as the largest numbers.
class H265RandomElements {
 public:
  H265RandomElements(const H265ParameterSets::Slice &slice, size_t trees,
                     bool are_wild, std::mt19937 &random)
      : slice_(slice), are_wild_(are_wild), left_(trees), random_(random) {}

  bool ok() const { return true; }
  void Start(H265Start) {}
  void KeepForBelow() {}
  void KeepForNext() {}
  void EndOfPart() {}
  void Restart() {}
  bool EndOfSlice(const H265Place &, bool) { return --left_ == 0; }
  uint8_t Padding(uint8_t) { return 0; }

  bool MergesOffsets(const H265Place &, bool, bool) { return Below(3) == 0; }
  uint32_t OffsetType(const H265Place &, uint32_t, uint32_t) {
    return Below(3);
  }
  uint32_t Offset(const H265Place &, uint32_t, uint32_t, uint32_t, uint32_t,
                  uint32_t most, uint32_t) {
    return Below(most + 1);
  }
  bool OffsetSign(const H265Place &, bool) { return IsEven(); }
  uint32_t OffsetBand(const H265Place &, uint32_t, uint32_t) {
    return Below(32);
  }
  uint32_t OffsetEdge(const H265Place &, uint32_t, uint32_t) {
    return Below(4);
  }

  bool Split(const H265Place &, uint32_t, bool) { return Below(3) != 0; }
  bool Lossless(const H265Place &, bool) { return Below(5) == 0; }
  bool Skipped(const H265Place &, uint32_t, bool) { return Below(5) == 0; }
  bool Intra(const H265Place &, bool) { return Below(3) == 0; }
  H265Shape Shape(const H265Place &place, bool is_smallest, bool may_be_unequal,
                  H265Shape) {
    if (place.is_intra)
      return IsEven() ? H265Shape::kWhole : H265Shape::kQuarters;
    if (is_smallest)
      return static_cast<H265Shape>(Below(place.size > 3 ? 4 : 3));
    if (may_be_unequal && IsEven()) return static_cast<H265Shape>(4 + Below(4));
    return static_cast<H265Shape>(Below(3));
  }
  bool HasSamples(const H265Place &, bool) { return Below(3) == 0; }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t &sample : samples) sample = static_cast<uint8_t>(Below(256));
  }

  using Modes = std::array<uint32_t, 3>;
  bool IsForeseen(const H265Place &, uint32_t, bool) { return IsEven(); }
  uint32_t ForeseenMode(const H265Place &, const Modes &, uint32_t) {
    return Below(3);
  }
  uint32_t OtherMode(const H265Place &, uint32_t, const Modes &, uint32_t) {
    return Below(32);
  }
  uint32_t ChromaMode(const H265Place &, uint32_t, uint32_t) {
    return Below(5);
  }

  bool Merges(const H265Place &, const H265Part &, bool) {
    return Below(3) == 0;
  }
  uint32_t Candidate(const H265Place &, const H265Part &, uint32_t most,
                     uint32_t) {
    return Below(most + 1);
  }
  uint32_t Lists(const H265Place &, const H265Part &, bool may_be_both,
                 uint32_t) {
    return Below(may_be_both ? 3 : 2);
  }
  uint32_t Reference(const H265Place &, const H265Part &, uint32_t most,
                     uint32_t) {
    return Below(most + 1);
  }
  std::array<int32_t, 2> Motion(const H265Place &, const H265Part &,
                                std::array<int32_t, 2>) {
    std::array<int32_t, 2> motion;
    for (int32_t &value : motion) {
      static constexpr std::array<uint32_t, 4> kMost = {0, 2, 20, 100};
      value = UpTo(kMost[Below(4)]);
      if (are_wild_ && Below(8) == 0) value = IsEven() ? INT16_MIN : INT16_MAX;
    }
    return motion;
  }
  bool Predictor(const H265Place &, const H265Part &, bool) { return IsEven(); }

  bool HasResidual(const H265Place &, bool) { return Below(4) != 0; }
  bool SplitTransform(const H265Place &, const H265Transform &, bool) {
    return IsEven();
  }
  bool HasChroma(const H265Place &, const H265Transform &, uint32_t, uint32_t,
                 std::array<uint32_t, 2>, bool) {
    return IsEven();
  }
  bool HasLuma(const H265Place &, const H265Transform &, uint32_t, bool) {
    return IsEven();
  }
  int32_t QuantizerChange(const H265Place &, int32_t) {
    if (are_wild_ && Below(4) == 0) return UpTo(64);
    // CuQpDeltaVal (7.4.9.14)
    auto below = static_cast<int32_t>(3 * (slice_.sequence.luma_bits - 8));
    return std::clamp(UpTo(30), -26 - below, 25 + below);
  }
  bool ChangesChromaQuantizer(const H265Place &, bool) { return IsEven(); }
  uint32_t ChromaQuantizer(const H265Place &, uint32_t most, uint32_t) {
    return Below(most + 1);
  }
  void Coefficients(const H265Place &, H265Block &block,
                    std::span<int32_t> values) {
    block.skips_transform = block.may_skip_transform && IsEven();
    uint32_t one_in = 1 + Below(12);
    // Most of a large block is 0.
    size_t end = IsEven() ? values.size() : std::min<size_t>(values.size(), 40);
    for (int32_t &value : values.first(end)) {
      if (Below(one_in) == 0) value = UpTo(Below(6) == 0 ? 60 : 2);
    }
    int32_t &one = values[Below(static_cast<uint32_t>(end))];
    // Of any size, up to the largest.
    if (Below(8) == 0) one = kH265MostCoefficient >> Below(15);
    if (Below(8) == 0) one = -one;
    if (are_wild_ && Below(32) == 0) one = INT16_MIN;
    if (one == 0) one = 1;
    if (block.hides_signs) HideSigns(block, values);
  }

 private:
  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  bool IsEven() { return Below(2) == 0; }
  int32_t UpTo(uint32_t most) {
    return static_cast<int32_t>(Below(2 * most + 1)) -
           static_cast<int32_t>(most);
  }

  // Makes the sum of a square even if the first one in it is not negative, and
  // odd if it is, where the sign is not coded (9.3.4.3 and 7.4.9.11).
  static void HideSigns(const H265Block &block, std::span<int32_t> values) {
    const H265Scan &squares = kH265Scans[block.scan][block.size - 2];
    const H265Scan &spots = kH265Scans[block.scan][2];
    for (uint32_t i = 0; i < 1U << (2 * block.size - 4); ++i) {
      int32_t *first = nullptr;
      uint32_t first_number = 0;
      uint32_t last_number = 0;
      uint32_t sum = 0;
      for (uint32_t j = 0; j < 16; ++j) {
        int32_t &value =
            values[((squares.rows[i] * 4U + spots.rows[j]) << block.size) +
                   squares.columns[i] * 4U + spots.columns[j]];
        if (value == 0) continue;
        if (first == nullptr) {
          first = &value;
          first_number = j;
        }
        last_number = j;
        sum += static_cast<uint32_t>(std::abs(value));
      }
      if (first == nullptr || last_number - first_number <= 3) continue;
      if ((sum % 2 == 1) == (*first < 0)) continue;
      // The least has no other sign, but one more makes the sum odd.
      *first = *first == INT16_MIN ? *first + 1 : -*first;
    }
  }

  const H265ParameterSets::Slice &slice_;
  bool are_wild_;
  size_t left_;
  std::mt19937 &random_;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_H265_RANDOM_ELEMENTS_H_
