// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The gate of every conversion (GateState, refold/core/gate.h).
//
// Claim: for an original of any size and a rebuilt object that may be anything,
// the gate says "same" only if the sizes are equal and so is every byte; and it
// does say so then.
//
// The claim is of one position `k`, which is any. `Ghost` has the bytes that
// the two objects have there. Proved: the invariant holds before the first
// byte; a step with any two bytes keeps it; and it gives the claim at the end.
//
// In lean/Refold/Gate.lean: the loop of Compare reads the bytes from `compared`
// on from both objects and gives each pair to one step, in their order. It ends
// early only without evidence: when a read fails or a pair differs.
#include <cstdint>

#include "refold/core/gate.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

struct Ghost {
  uint64_t k = 0;
  uint8_t original = 0;
  uint8_t rebuilt = 0;
  // Whether all pairs so far were equal: for the claim that sound data passes.
  bool all_equal = true;
};

bool Invariant(const GateState &gate, const Ghost &ghost) {
  bool sound =
      !gate.same || gate.compared <= ghost.k || ghost.original == ghost.rebuilt;
  return sound && gate.same == ghost.all_equal;
}

void Prove() {
  uint64_t original_size = AnyNumber();
  uint64_t rebuilt_size = AnyNumber();
  Ghost ghost = {.k = AnyNumber(), .original = AnyByte(), .rebuilt = AnyByte()};
  Check(Invariant(GateState(), ghost), "base");

  GateState gate = {.compared = AnyNumber(), .same = AnyBool()};
  ghost.all_equal = AnyBool();
  Assume(gate.compared <= original_size);
  Assume(Invariant(gate, ghost));

  if (gate.Same(original_size, rebuilt_size)) {
    Check(original_size == rebuilt_size, "sizes");
    if (ghost.k < original_size) {
      Check(ghost.original == ghost.rebuilt, "bytes");
    }
  } else {
    Check(original_size != rebuilt_size || !ghost.all_equal ||
              gate.compared != original_size,
          "sound-data-refused");
  }

  Assume(gate.compared < original_size);
  uint8_t original = AnyByte();
  uint8_t rebuilt = AnyByte();
  if (gate.compared == ghost.k) {
    Assume(original == ghost.original && rebuilt == ghost.rebuilt);
  }
  uint64_t before = gate.compared;
  gate.Step(original, rebuilt);
  ghost.all_equal = ghost.all_equal && original == rebuilt;
  Check(gate.compared == before + 1, "count");
  Check(Invariant(gate, ghost), "step");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
