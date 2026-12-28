// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of a GameCube disc, sorted by what kind they are, for measuring.
// Storing a disc needs no names (gamecube_disc.h).
#ifndef REFOLD_GAMECUBE_FILES_H_
#define REFOLD_GAMECUBE_FILES_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct FilesOfAKind {
  // The end of their names from the last point on, in small letters. That may
  // be as good as a name, so what is not a point and up to 4 letters and digits
  // is "other". "program" is what a disc has outside of its table: the main
  // program and its loader.
  std::string kind;
  uint64_t size = 0;
  // All of `size`, or if that is more than what was asked for, four stretches
  // from all over them. Each begins at a multiple of 32 bytes, as what is
  // packed may hang on where the numbers in it lie. It reads the image.
  std::unique_ptr<const Bytes> sample;
};

// The largest first. As in the store, a file of padding alone is left out
// (gamecube_disc.h), and so is one that shares bytes with a file before it.
// kInvalidArgument if the table of the disc is damaged. The image must outlive
// the samples.
absl::StatusOr<std::vector<FilesOfAKind>> SortGameCubeFiles(
    const Bytes &image, uint64_t sample_size);

}  // namespace refold

#endif  // REFOLD_GAMECUBE_FILES_H_
