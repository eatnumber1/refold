// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/place.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

// The number is the version of this form.
constexpr std::string_view kMagic = "refold place 1\n";

}  // namespace

std::string EncodePlace(const Place &place) {
  std::string out(kMagic);
  AppendId(out, place.object);
  AppendNumber(out, place.size);
  AppendNumber(out, static_cast<uint64_t>(place.modified_seconds));
  AppendNumber(out, place.modified_nanoseconds);
  AppendText(out, place.path);
  AppendHash(out);
  return out;
}

absl::StatusOr<Place> DecodePlace(std::string_view bytes) {
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a place is wrong");
  }
  Decoder decoder = {.left = bytes};
  bool known = decoder.Bytes(kMagic.size()) == kMagic;
  Place place;
  place.object = TakeId(decoder);
  place.size = decoder.Number();
  place.modified_seconds = static_cast<int64_t>(decoder.Number());
  place.modified_nanoseconds = decoder.Number32();
  place.path = decoder.Text();
  if (!known || !decoder.ok || !decoder.left.empty()) {
    return absl::DataLossError("A place is of a form that is not known");
  }
  return place;
}

}  // namespace refold
