// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the numbers of a JPEG picture in less than its Huffman code takes, and
// gives them back exactly. Each number is foreseen from the blocks to the left
// and above, from the numbers of its block that came before, and from the other
// components, and only how it differs from that is written. What foresees
// learns from each number after it, so the reader does all of the work again,
// and takes as long as the writer.
//
// `Float` is as in refold/jpeg_coder.h. Stored data depends on every number in
// here, and on the order in which they are added.
#ifndef REFOLD_JPEG_MODEL_H_
#define REFOLD_JPEG_MODEL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"

namespace refold {

template <class Float>
class JpegModel {
 public:
  // One that writes the rows of MCUs from anywhere in a picture. For
  // `table_bits` see JpegCoder. The reader needs the same.
  JpegModel(const JpegLayout &layout, uint32_t table_bits);
  // One that reads what such a one wrote. Anything can be read, damaged or not.
  JpegModel(const JpegLayout &layout, uint32_t table_bits,
            std::span<const uint8_t> bytes);
  ~JpegModel();
  JpegModel(const JpegModel &) = delete;
  JpegModel &operator=(const JpegModel &) = delete;

  // Codes the next row. When it reads, it sets `row` to what was written, whose
  // numbers are all less than kJpegLimit, up or down. Those that it writes must
  // be so too.
  //
  // Takes from `numbers_left` how many it coded, which is JpegMcuRow::Numbers()
  // of what was written. If there are more, false: the others become 0, and
  // take hardly any time.
  bool Code(JpegMcuRow &row, uint64_t &numbers_left);

  // What was written, at the end.
  std::vector<uint8_t> Finish();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

extern template class JpegModel<ExactFloat>;
extern template class JpegModel<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_JPEG_MODEL_H_
