// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measures a whole 7z archive, and the 7z archives inside it, into JSON
// records (README.md, "The records").
#ifndef REFOLD_SURVEY_H_
#define REFOLD_SURVEY_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "nlohmann/json.hpp"
#include "refold/cd_image_scanner.h"
#include "refold/measure.h"

namespace refold {

// An object keeps the order in which its fields were added.
using Json = nlohmann::ordered_json;

// The number in `object`'s `field`, 0 if there is none.
uint64_t NumberIn(const Json &object, std::string_view field);
double RealIn(const Json &object, std::string_view field);
// Whether `object` has the field, and it is not false or empty.
bool Has(const Json &object, std::string_view field);

// Calls these for the archive itself, not for the archives inside it.
struct SurveyCallbacks {
  // The record of a block that an earlier run finished, or null.
  absl::FunctionRef<Json(size_t block)> find_block;
  // Gets the record of each block as it is finished. An error ends the survey.
  absl::FunctionRef<absl::Status(size_t block, const Json &record)> on_block;
};

// The record of the archive in `file`. What cannot be measured is a part of
// the record; an error is kCancelled or on_block's.
absl::StatusOr<Json> SurveyArchive(const bedrock::FileDescriptor &file,
                                   const MeasureOptions &options,
                                   SurveyCallbacks callbacks);
// That of an archive in several volumes, which are at least one.
absl::StatusOr<Json> SurveyVolumes(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
    const MeasureOptions &options, SurveyCallbacks callbacks);

// A field for each count.
Json CdImageJson(const CdImageCounts &counts);

// The record of an archive or a directory that could not be read at all.
Json FailureRecord(const absl::Status &status);

}  // namespace refold

#endif  // REFOLD_SURVEY_H_
