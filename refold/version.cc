// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/version.h"

#include <string_view>

#include "refold/version_stamp.h"

namespace refold {

std::string_view RefoldVersion() {
  std::string_view version = version_stamp;
  return version.empty() ? "unknown" : version;
}

}  // namespace refold
