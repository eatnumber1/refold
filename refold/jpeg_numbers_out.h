// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How the scans of JPEG write the numbers of blocks (ITU-T T.81, annex F). What
// is stored as the choices of a scan is made again with this.
#ifndef REFOLD_JPEG_NUMBERS_OUT_H_
#define REFOLD_JPEG_NUMBERS_OUT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"

namespace refold {

// Where the coding of a scan is between two rows of MCUs.
struct JpegScanState {
  // Of each component, the first number of the last block.
  std::array<int16_t, kMostJpegComponents> firsts = {};
  JpegBitsLeft left;
  // Whether the last byte before a marker is filled with ones.
  bool fills_with_ones = true;
};

// Whatever takes a code is false if there is none.
class JpegNumbersOut {
 public:
  // Both have to outlive this. Finish moves `state` on.
  JpegNumbersOut(std::vector<uint8_t> &out, JpegScanState &state)
      : state_(state), out_(out), bits_(out, state.left) {}

  // No more than 16.
  void Bits(uint32_t bits, uint32_t count) { bits_.Put(bits, count); }
  bool Symbol(const JpegHuffmanCode &code, uint32_t symbol);
  // The first number of a block, as how far it is from that of the block before
  // it.
  bool First(const JpegHuffmanCode &code, size_t component, int16_t value);
  // Another number of a block, which is not 0, and so many zeros before it.
  bool Other(const JpegHuffmanCode &code, uint32_t zeros, int16_t value);
  // Ends the last byte, and writes the marker with this number.
  void Restart(uint32_t number);
  // Ends the rows, and the scan if they are the last.
  void Finish(bool is_last);

 private:
  JpegScanState &state_;
  std::vector<uint8_t> &out_;
  JpegBitsOut bits_;
};

}  // namespace refold

#endif  // REFOLD_JPEG_NUMBERS_OUT_H_
