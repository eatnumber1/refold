// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every function that a recipe may name.
#ifndef REFOLD_FUNCTIONS_H_
#define REFOLD_FUNCTIONS_H_

#include <string>

#include "refold/function_set.h"

namespace refold {

// A store that is opened without one of them cannot read what that one makes.
// Old versions stay in it, unless the owner says that no store needs one
// (DESIGN.md, section 6.8). These are DecodingFunctions in processes of their
// own (refold/isolated.h), and OrderingFunctions.
Functions AllFunctions(const std::string &scratch);

// Those that decode what came from anywhere. In the process that calls them, a
// fault of one can harm everything else. `scratch` is a directory for files
// without a name, as large as what is unpacked (refold/spool.h).
Functions DecodingFunctions(const std::string &scratch);
// The few that only put bytes in another order.
Functions OrderingFunctions();

}  // namespace refold

#endif  // REFOLD_FUNCTIONS_H_
