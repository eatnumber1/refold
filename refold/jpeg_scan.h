// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the headers of a JPEG picture (ITU-T T.81), and writes its scan from
// the numbers that this codes. Whoever stores the headers and the numbers can
// make the file again.
//
// It knows pictures of 8 bits whose one scan has all of their components
// ("baseline" and "extended sequential", with Huffman codes): what cameras and
// phones write.
#ifndef REFOLD_JPEG_SCAN_H_
#define REFOLD_JPEG_SCAN_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/jpeg_blocks.h"
#include "refold/jpeg_huffman.h"

namespace refold {

// How long the headers that say how a scan is coded may be.
inline constexpr size_t kMostJpegHeaders = size_t{1} << 16;

// What the headers say of a scan.
struct JpegScan {
  JpegLayout layout;
  // The codes for how many bits a number has: of each component, for the first
  // of a block, which is written as how far it is from that of the block
  // before, and for the others.
  std::vector<JpegHuffmanCode> first_codes;
  std::vector<JpegHuffmanCode> other_codes;
  // After so many MCUs, a marker follows and all begins anew. 0 for never.
  uint32_t restart_interval = 0;
};

// How long the headers at the beginning of `bytes` are, from any segment on to
// the end of the one that begins a scan. nullopt if they are none, longer than
// `bytes`, or longer than kMostJpegHeaders.
std::optional<size_t> JpegHeadersSize(std::span<const uint8_t> bytes);

// What such headers say, which are all of `headers`. nullopt if that is not
// known here, or not all that it takes.
std::optional<JpegScan> ReadJpegHeaders(std::span<const uint8_t> headers);

// Where the coding of a scan is between two rows of MCUs.
struct JpegScanState {
  // Of each component, the first number of the last block.
  std::array<int16_t, kMostJpegComponents> firsts = {};
  JpegBitsLeft left;
  // Whether the last byte before a marker is filled with ones.
  bool fills_with_ones = true;
};

// Appends the bytes of the row of MCUs with this number to `out`, and moves
// `state` on. The last row ends with the last byte of the scan. False if a
// number has no code, or `state` is none. Then `out` and `state` may be
// anything.
bool WriteJpegRow(const JpegScan &scan, uint32_t row_number,
                  const JpegMcuRow &row, JpegScanState &state,
                  std::vector<uint8_t> &out);

}  // namespace refold

#endif  // REFOLD_JPEG_SCAN_H_
