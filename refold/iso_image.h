// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the files of an ISO 9660 image, as data discs have it. It is only read
// to choose how the image is stored, so nothing that is stored depends on it.
#ifndef REFOLD_ISO_IMAGE_H_
#define REFOLD_ISO_IMAGE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct IsoFile {
  // With its directories, as the primary volume has it but for the version.
  std::string name;
  uint64_t offset = 0;
  uint64_t size = 0;

  bool operator==(const IsoFile &) const = default;
};

// The files that are not empty, by where they lie. None goes over another or
// over the end of the image: of two in one place it is the longest, and what is
// damaged, or in no one piece, is left out. nullopt if it is no such image, and
// an error only if it cannot be read.
absl::StatusOr<std::optional<std::vector<IsoFile>>> FindIsoFiles(
    const Bytes &image);

}  // namespace refold

#endif  // REFOLD_ISO_IMAGE_H_
