// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether what functions reach is the same in two versions of a program
// (changed_code.bzl).
#ifndef TOOLS_CHANGED_CODE_H_
#define TOOLS_CHANGED_CODE_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace refold {

// The functions refold::NAMEFunction that refold::AllFunctions, or what it
// calls, names in `module`: LLVM's text of a program (llvm-dis). By
// NAMEFunction, sorted.
absl::StatusOr<std::vector<std::string>> FunctionsIn(std::string_view module);

// A line for each part of the code of `functions` that is another in `now` than
// in `before`, each such a text, with which of them reach it. A function is
// refold::NAME, which AllFunctions of `now` has to reach. Empty if all is the
// same. A function of `before` that is in neither `functions` nor `not_frozen`
// has a line too.
//
// The code of a function is all that it refers to, and what that does: other
// functions, constants, and through the table of an object all that is virtual
// in its class. Two are the same if they are the same step by step and each
// thing that one refers to is the same as what the other does at that place,
// whatever it is called. What only is declared is the same if it has the same
// name, but what is refold's own has to be there. How AllFunctions calls a
// function is not compared, so it may be given nothing but a text, the
// directory for its files.
//
// Not compared are the places in the source that errors carry, the names of
// types, and functions that run by themselves when the program starts:
// -Wglobal-constructors allows none in refold.
absl::StatusOr<std::string> ChangedCode(
    std::string_view before, std::string_view now,
    const std::vector<std::string> &functions,
    const std::vector<std::string> &not_frozen);

}  // namespace refold

#endif  // TOOLS_CHANGED_CODE_H_
