// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the models of H.265's elements foresee them from: the elements around
// each, in its picture and in one before. Stored data depends on all of it.
#ifndef REFOLD_H265_AROUND_H_
#define REFOLD_H265_AROUND_H_

#include <cstdint>
#include <deque>
#include <optional>

#include "refold/h264_measures.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"

namespace refold {

// The cells around a block: to the left of its first sample, above it, above
// and to the right of it, and in the same place of a picture before. nullptr
// for one that is not there.
struct H265Around {
  const H265Cell *left = nullptr;
  const H265Cell *above = nullptr;
  const H265Cell *right = nullptr;
  const H265Cell *before = nullptr;
};

// The picture that is coded, and some before it.
class H265Pictures {
 public:
  // Before each slice, in the order of the stream: whether it begins a picture.
  // Nothing if it depends on another that was not the last one, or if no walk
  // over it can be done.
  std::optional<bool> Begin(const H265ParameterSets::Slice &slice);

  H265Picture &last() { return last_; }
  const H265Picture &last() const { return last_; }
  // In the picture before that is closest in the order of showing.
  const H265Cell *Before(uint32_t x, uint32_t y) const {
    return closest_ == nullptr ? nullptr : closest_->Find(x, y);
  }
  H265Around AroundOf(uint32_t x, uint32_t y, uint32_t width) const {
    // One less than 0 is no place of the picture.
    return {.left = last_.Find(x - 1, y),
            .above = last_.Find(x, y - 1),
            .right = last_.Find(x + width, y - 1),
            .before = Before(x, y)};
  }
  // What the trees to the left and above of one have for a plane, or for the
  // class of their edges.
  uint32_t OffsetsNear(uint32_t tree, uint32_t plane) const;

 private:
  H265Picture last_;
  // The ones before it.
  std::deque<H265Picture> before_;
  const H265Picture *closest_ = nullptr;
};

namespace h265_measures {

using h264_measures::Rough;

// What a cell says, or `none` if it is not there.
template <class Value>
int32_t Of(const H265Cell *cell, Value H265Cell::*member, int32_t none) {
  return cell == nullptr ? none : static_cast<int32_t>(cell->*member);
}
inline int32_t KindOf(const H265Cell *cell) {
  return Of(cell, &H265Cell::kind, 0);
}
inline int32_t CountOf(const H265Cell *cell) {
  return Rough(Of(cell, &H265Cell::count, 0));
}
inline int32_t CandidateOf(const H265Cell *cell) {
  return Of(cell, &H265Cell::candidate, 12);
}
inline bool IsMerged(const H265Cell *cell) {
  return CandidateOf(cell) < H265Cell::kNoCandidate;
}
inline int32_t ModeOf(const H265Cell *cell) {
  return cell != nullptr && cell->is_intra() ? cell->mode : 40;
}
// Whether it has coefficients of a plane, or 2.
inline int32_t Has(const H265Cell *cell, uint32_t plane) {
  return cell == nullptr ? 2 : cell->has >> plane & 1;
}
// Which lists it uses.
inline int32_t ListsOf(const H265Cell *cell) {
  if (cell == nullptr) return 9;
  return (cell->references[0] >= 0 ? 1 : 0) +
         (cell->references[1] >= 0 ? 2 : 0) + (IsMerged(cell) ? 4 : 0);
}
inline int32_t ReferenceOf(const H265Cell *cell, uint32_t list) {
  return cell == nullptr ? -3 : cell->references[list];
}
inline int32_t MotionOf(const H265Cell *cell, uint32_t list,
                        uint32_t coordinate) {
  return cell == nullptr ? 0 : cell->motion[list][coordinate];
}
// How its motion of a list is known.
inline int32_t MotionKind(const H265Cell *cell, uint32_t list) {
  if (cell == nullptr) return 4;
  if (cell->is_intra()) return 3;
  if (IsMerged(cell)) return 2;
  return cell->references[list] >= 0 ? 1 : 0;
}
}  // namespace h265_measures
}  // namespace refold

#endif  // REFOLD_H265_AROUND_H_
