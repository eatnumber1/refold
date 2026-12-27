// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The archives that RARLAB's rar made (BUILD.bazel), for tests.
#ifndef REFOLD_TESTONLY_RAR_REAL_RARS_H_
#define REFOLD_TESTONLY_RAR_REAL_RARS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/testonly/rar3_files.h"

namespace refold {

// The names of all archives.
std::vector<std::string> RealRars();
// The paths of an archive's volumes in their order.
std::vector<std::string> VolumesOfRealRar(std::string_view name);
// Its files as they are packed, whole even if volumes split them, with the
// contents that they were made of. None for an archive that packs nothing.
absl::StatusOr<std::vector<Rar3File>> FilesOfRealRar(std::string_view name);

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR_REAL_RARS_H_
