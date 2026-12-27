// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/workspace_status.sh says what the commit is.
#include "refold/version_stamp.h"

#ifndef STABLE_REFOLD_COMMIT
#define STABLE_REFOLD_COMMIT ""
#endif

namespace refold {

extern const char *const version_stamp;
const char *const version_stamp = STABLE_REFOLD_COMMIT;

}  // namespace refold
