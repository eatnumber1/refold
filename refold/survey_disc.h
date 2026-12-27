// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Surveys CD images that are not in an archive: a sheet and the files it names,
// each of which is read once.
#ifndef REFOLD_SURVEY_DISC_H_
#define REFOLD_SURVEY_DISC_H_

#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/measure.h"
#include "refold/survey.h"

namespace refold {

// One of the files of a set.
struct SurveyedDiscFile {
  // A sheet's names are looked for in its own directory first.
  std::string directory;
  std::string name;
  const bedrock::FileDescriptor *absl_nonnull file;
};

// Whether a file with this name says that the files given with it are those of
// a CD image, and not the volumes of an archive.
bool IsNamedLikeDiscFile(std::string_view name);

// The "format" of a set's record.
inline constexpr std::string_view kLooseFormat = "loose CD image";

// The record of the set, where each file is a block. The sheets may be anywhere
// among the files, and there may be several or none. No image is read as long
// as a sheet cannot be, since the sheet says how. An error is kCancelled or
// on_block's.
absl::StatusOr<Json> SurveyDisc(std::span<const SurveyedDiscFile> files,
                                const MeasureOptions &options,
                                SurveyCallbacks callbacks);

}  // namespace refold

#endif  // REFOLD_SURVEY_DISC_H_
