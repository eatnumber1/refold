// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The picture that a camera's sensor took, made again from a record that takes
// much less (refold/sensor_model.h).
//
// A picture is rows of samples, each of 2 bytes with the lower one first, and
// nothing between them. That is how Sony's ARW has it. What else is in a file
// does not matter here.
#ifndef REFOLD_SENSOR_PACK_H_
#define REFOLD_SENSOR_PACK_H_

#include <cstddef>
#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

struct SensorPackOptions {
  // Whether it is of a camera with a small lens over every 14 or so samples,
  // and written as Lytro's cameras do, with 4 samples of 10 bits in 5 bytes
  // (refold/ten_bits.h). Otherwise each sample has 2 bytes, the lower one
  // first.
  bool has_lenses = false;
  // How many rows a chunk has; the last may have up to half as many more. This
  // is no part of how chunks are stored. A read makes a whole chunk. It is
  // even, so that each chunk begins with the same colours.
  size_t chunk_rows = 256;
};

// Writes the record of `picture` to `out`, an empty file. False if it is none
// that a record can have: its rows are not of `width` samples, or a sample is
// too large. Then what is in `out` is of no use.
absl::StatusOr<bool> WriteSensorPicture(const SensorPackOptions &options,
                                        const Bytes &picture, size_t width,
                                        const bedrock::FileDescriptor &out);

// "sensor-picture": the picture, from the record. It has no parameters.
std::unique_ptr<const Function> SensorPictureFunction();
// "lens-picture": the same, from a record that was written with has_lenses.
std::unique_ptr<const Function> LensPictureFunction();

}  // namespace refold

#endif  // REFOLD_SENSOR_PACK_H_
