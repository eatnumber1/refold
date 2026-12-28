// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_plain_scan.h"

#include <cstddef>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_scan.h"

namespace refold {

JpegScan PlainJpegScan(const JpegLayout &layout) {
  JpegHuffmanCode first;
  JpegHuffmanCode other;
  // They are right.
  (void)first.Set(kPlainFirstCounts, kPlainFirstSymbols, 0xFF);
  (void)other.Set(kPlainOtherCounts, kPlainOtherSymbols, 0xFF);
  size_t components = layout.components.size();
  return {.layout = layout,
          .first_codes = {components, first},
          .other_codes = {components, other},
          .restart_interval = layout.mcus_across};
}

}  // namespace refold
