// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the numbers of a JPEG picture as JpegModel does (refold/jpeg_model.h),
// in about 3% more than that, and some five times as fast. What is foreseen of
// a number only chooses the contexts of its bits, where JpegModel works out the
// chance of each bit from it.
//
// `Float` is as in refold/exact_float.h. Stored data depends on every number in
// here, and on the order in which they are added.
#ifndef REFOLD_JPEG_QUICK_MODEL_H_
#define REFOLD_JPEG_QUICK_MODEL_H_

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"

namespace refold {

template <class Float>
class JpegQuickModel {
 public:
  // One that writes the rows of MCUs from anywhere in a picture. For
  // `table_bits` see JpegQuickCoder. The reader needs the same.
  JpegQuickModel(const JpegLayout &layout, uint32_t table_bits);
  // One that reads what such a one wrote. Anything can be read, damaged or not.
  JpegQuickModel(const JpegLayout &layout, uint32_t table_bits,
                 std::span<const uint8_t> bytes);
  ~JpegQuickModel();
  JpegQuickModel(const JpegQuickModel &) = delete;
  JpegQuickModel &operator=(const JpegQuickModel &) = delete;

  // As JpegModel::Code().
  bool Code(JpegMcuRow &row, uint64_t &numbers_left);

  // What was written, at the end.
  std::vector<uint8_t> Finish();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

extern template class JpegQuickModel<ExactFloat>;
extern template class JpegQuickModel<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_JPEG_QUICK_MODEL_H_
