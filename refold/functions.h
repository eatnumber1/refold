// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every function that a recipe may name.
#ifndef REFOLD_FUNCTIONS_H_
#define REFOLD_FUNCTIONS_H_

#include <memory>
#include <string>

#include "refold/core/pieces.h"
#include "refold/store.h"

namespace refold {

// "join": its inputs, one after another. It has no parameters.
std::shared_ptr<const Function> JoinFunction();

// A store that is opened without one of them cannot read what that one makes.
// Old versions stay in it, unless the owner says that no store needs one
// (DESIGN.md, section 6.8). All but the few that only put bytes in
// another order run in processes of their own (refold/isolated.h). `scratch` is
// a directory for files without a name, as large as what is unpacked
// (refold/spool.h).
Functions AllFunctions(const std::string &scratch);

}  // namespace refold

#endif  // REFOLD_FUNCTIONS_H_
