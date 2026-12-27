// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which refold this is.
#ifndef REFOLD_VERSION_H_
#define REFOLD_VERSION_H_

#include <string_view>

namespace refold {

// The commit that the program was built from, with "-changed" if the tree had
// changes that were not committed. "unknown" in a build that was not told, such
// as that of a test.
std::string_view RefoldVersion();

}  // namespace refold

#endif  // REFOLD_VERSION_H_
