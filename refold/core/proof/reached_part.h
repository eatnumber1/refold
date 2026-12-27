// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Like Reached, for a harness that proves several things apart.
#ifndef REFOLD_CORE_PROOF_REACHED_PART_H_
#define REFOLD_CORE_PROOF_REACHED_PART_H_

#include <string_view>

#include "refold/core/proof/harness.h"

namespace refold {

// Last in a part of a harness. `part` is a literal, and one of the `parts` of
// its core_proof.
inline void ReachedPart([[maybe_unused]] std::string_view part) {
#ifdef VACUITY
  Check(false, part);
#endif
}

}  // namespace refold

#endif  // REFOLD_CORE_PROOF_REACHED_PART_H_
