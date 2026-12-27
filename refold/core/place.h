// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where an object lies that is a file outside the store, such as an archive
// that is left where it is, as the store keeps it.
#ifndef REFOLD_CORE_PLACE_H_
#define REFOLD_CORE_PLACE_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "refold/core/recipe.h"

namespace refold {

struct Place {
  ObjectId object;
  uint64_t size = 0;
  // When the file was changed last, since 1970. If that or the size is another
  // one, the file is not known to be the object any more.
  int64_t modified_seconds = 0;
  uint32_t modified_nanoseconds = 0;
  // From the root of the file system on.
  std::string path;

  bool operator==(const Place &) const = default;
};

// Two equal places have the same bytes.
std::string EncodePlace(const Place &place);

// kDataLoss unless `bytes` are what EncodePlace wrote.
absl::StatusOr<Place> DecodePlace(std::string_view bytes);

}  // namespace refold

#endif  // REFOLD_CORE_PLACE_H_
