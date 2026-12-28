// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Slices of H.264 that no encoder would make: a side of H264Walk
// (refold/h264_slice.h) that gives random elements.
#ifndef REFOLD_TESTONLY_H264_RANDOM_ELEMENTS_H_
#define REFOLD_TESTONLY_H264_RANDOM_ELEMENTS_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <span>

#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

// Gives a walk the elements of `macroblocks` macroblocks: any that a decoder
// takes, wherever they stand. If they are wild, also those that the walk takes
// but a decoder may not, such as the largest numbers.
class H264RandomElements {
 public:
  H264RandomElements(const H264ParameterSets::Slice &slice, size_t macroblocks,
                     bool are_wild, std::mt19937 &random)
      : are_wild_(are_wild),
        has_cabac_(slice.parameters.has_cabac),
        type_(slice.header.type),
        references_(slice.header.references),
        left_(macroblocks),
        random_(random) {}
  bool ok() const { return true; }
  const std::set<uint8_t> &quarter_types() const { return quarter_types_; }

  bool Skipped(const H264Place &, uint32_t, bool) { return Below(6) == 0; }
  bool EndOfSlice(const H264Place &, bool) { return --left_ == 0; }
  bool Transform8x8(const H264Place &, uint32_t, bool) { return Below(2) == 0; }
  uint8_t Type(const H264Place &, uint32_t, uint8_t) {
    if (type_ == H264SliceType::kI || Below(12) == 0) {
      uint32_t kind = Below(6);
      if (kind == 0) return kH264Samples;
      if (kind < 3) return kH264Intra;
      if (are_wild_) return static_cast<uint8_t>(kH264Intra + 1 + Below(24));
      // The mode that needs no neighbour, with any coefficients.
      return static_cast<uint8_t>(kH264Intra + 1 + 4 * Below(6) + 2);
    }
    if (type_ == H264SliceType::kP) return static_cast<uint8_t>(Below(4));
    return static_cast<uint8_t>(Below(3) == 0 ? 22 : Below(23));
  }
  bool OnlyFirst(const H264Place &, bool) { return Below(2) == 0; }
  uint8_t QuarterType(const H264Place &, uint8_t) {
    auto type =
        static_cast<uint8_t>(Below(type_ == H264SliceType::kP ? 4 : 13));
    quarter_types_.insert(type);
    return type;
  }
  uint32_t Reference(const H264Place &place, uint32_t, uint32_t) {
    return Below(references_[place.list]);
  }
  int32_t Motion(const H264Place &, uint32_t, uint32_t, int32_t) {
    if (are_wild_ && Below(8) == 0) {
      return Below(2) == 0 ? INT16_MIN : INT16_MAX;
    }
    static constexpr std::array<uint32_t, 4> kMost = {0, 2, 20, 100};
    return UpTo(kMost[Below(4)]);
  }
  int8_t IntraMode(const H264Place &, int8_t) {
    return static_cast<int8_t>(static_cast<int32_t>(are_wild_ ? Below(9) : 0) -
                               1);
  }
  uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t) {
    return static_cast<uint8_t>(are_wild_ ? Below(4) : 0);
  }
  bool HasLuma(const H264Place &, uint32_t, bool) { return Below(2) == 0; }
  uint8_t HasChroma(const H264Place &, uint32_t, uint32_t, uint8_t) {
    return static_cast<uint8_t>(Below(3));
  }
  int32_t QuantizerChange(const H264Place &, bool, int32_t) {
    if (Below(2) == 0) return 0;
    if (are_wild_) return UpTo(100);
    // It stays near the slice's.
    int32_t change = UpTo(3) - quantizer_;
    quantizer_ += change;
    return change;
  }
  bool Coefficients(const H264Place &, H264Block kind, uint32_t, uint32_t,
                    std::span<int32_t> values) {
    std::ranges::fill(values, 0);
    // CABAC has no way to say that an 8x8 block has none.
    bool may_be_empty = kind != H264Block::kLuma8x8 || !has_cabac_;
    if (may_be_empty && Below(3) == 0) return false;
    uint32_t one_in = 1 + Below(8);
    for (int32_t &value : values) {
      if (Below(one_in) != 0) continue;
      value = UpTo(are_wild_ && Below(4) == 0 ? 60 : 2);
    }
    if (are_wild_ && Below(8) == 0) {
      // Of any size, up to the largest.
      values[Below(static_cast<uint32_t>(values.size()))] =
          kH264MostCoefficient >> Below(25);
    }
    int32_t &one = values[Below(static_cast<uint32_t>(values.size()))];
    // With small quantizers the samples stay within 16 bits, as a stream has to
    // see to (8.5.12).
    if (!are_wild_) one = UpTo(60);
    if (one == 0) one = 1;
    return true;
  }
  uint8_t Padding(uint8_t) { return 0; }
  void Samples(std::span<uint8_t> samples) {
    for (uint8_t &sample : samples) sample = static_cast<uint8_t>(Below(256));
  }

 private:
  uint32_t Below(uint32_t end) {
    return static_cast<uint32_t>(random_() % end);
  }
  int32_t UpTo(uint32_t most) {
    return static_cast<int32_t>(Below(2 * most + 1)) -
           static_cast<int32_t>(most);
  }

  bool are_wild_;
  bool has_cabac_;
  H264SliceType type_;
  std::array<uint32_t, 2> references_;
  size_t left_;
  // How far the quantizer is from the slice's.
  int32_t quantizer_ = 0;
  std::mt19937 &random_;
  std::set<uint8_t> quarter_types_;
};

}  // namespace refold

#endif  // REFOLD_TESTONLY_H264_RANDOM_ELEMENTS_H_
