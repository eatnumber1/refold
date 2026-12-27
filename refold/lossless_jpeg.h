// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Lossless JPEG (ITU-T T.81, process 14) as DNG files have it: each sample is
// foreseen as the one before it of its component. What a stream has besides its
// samples is its header, which has the Huffman tables, and what follows the
// scan. With the same tables there is one way to write the samples, but for the
// bits that fill the last byte.
#ifndef REFOLD_LOSSLESS_JPEG_H_
#define REFOLD_LOSSLESS_JPEG_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/statusor.h"

namespace refold {

struct LosslessJpeg {
  // Of samples, which the components take in turn.
  size_t row_samples = 0;
  size_t rows = 0;
  // Row after row.
  std::vector<uint16_t> samples;
  // The stream begins with so many bytes of header.
  size_t header_size = 0;
  // Whether ones fill the last byte, or zeros.
  bool fills_with_ones = false;
  // Where what follows the scan begins.
  size_t scan_end = 0;
};

// kInvalidArgument if `stream` is none, or none that WriteLosslessJpeg gives
// again: it was asked. One with more than `most_samples` is none either.
absl::StatusOr<LosslessJpeg> ReadLosslessJpeg(std::span<const uint8_t> stream,
                                              size_t most_samples);

// The header and the scan of `samples`. kInvalidArgument if the header is of
// something else, or its tables have no code that a sample needs.
absl::StatusOr<std::vector<uint8_t>> WriteLosslessJpeg(
    std::span<const uint8_t> header, std::span<const uint16_t> samples,
    bool fills_with_ones);

}  // namespace refold

#endif  // REFOLD_LOSSLESS_JPEG_H_
