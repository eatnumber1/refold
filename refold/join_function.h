// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_JOIN_FUNCTION_H_
#define REFOLD_JOIN_FUNCTION_H_

#include <memory>

#include "refold/core/pieces.h"

namespace refold {

// "join": its inputs, one after another. It has no parameters.
std::unique_ptr<const Function> JoinFunction();

}  // namespace refold

#endif  // REFOLD_JOIN_FUNCTION_H_
