// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The search for a circle of recipes (ComeUpon, refold/core/reach_step.h).
//
// Claim: in a graph of any size, if the search ends without finding the target,
// no chain of inputs leads from where it began to the target.
//
// The claim is of one object `a` that is any, and of one of its inputs `b`,
// which is any too. The stand-in for the sets knows of these two only. Proved:
// a step keeps the invariant: a seen object is still to be looked at or was
// looked at; and an input that a step came upon is seen, and not the target.
//
// In lean/Refold/Reach.lean: the search comes upon all it begins with, and upon
// each input of an object when it looks at it, and ends when nothing is left to
// look at. Then all it saw was looked at, so each input of a seen object is
// seen, and so is every object on a chain from the beginning. None of them is
// the target.
//
// On paper: it ends, since an object is looked at once.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/core/reach_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

struct Ghost {
  uint64_t a = 0;
  bool seen = false;
  bool later = false;
  bool looked_at = false;
};

struct Nodes {
  Ghost &ghost;
  // Of an object other than `a`: anything.
  bool new_object = false;
  bool put_off = false;

  bool Add(uint64_t id) {
    if (id != ghost.a) return new_object;
    bool added = !ghost.seen;
    ghost.seen = true;
    return added;
  }
  void LookAtLater(uint64_t id) {
    put_off = true;
    if (id == ghost.a) ghost.later = true;
  }
};

bool Invariant(const Ghost &ghost) {
  return ghost.seen == (ghost.later || ghost.looked_at) &&
         !(ghost.later && ghost.looked_at);
}

void Prove() {
  uint64_t target = AnyNumber();
  Ghost ghost = {.a = AnyNumber()};
  Check(Invariant(ghost), "base");

  ghost.seen = AnyBool();
  ghost.later = AnyBool();
  ghost.looked_at = AnyBool();
  Assume(Invariant(ghost));
  bool seen_before = ghost.seen;
  Nodes nodes = {.ghost = ghost, .new_object = AnyBool()};
  uint64_t b = AnyNumber();

  bool found = ComeUpon(nodes, b, target);

  Check(found == (b == target), "target");
  if (found) return;
  Check(Invariant(ghost), "step");
  if (b == ghost.a) {
    Check(ghost.seen, "seen");
    Check(nodes.put_off == !seen_before, "once");
  } else {
    Check(ghost.seen == seen_before, "others");
    Check(nodes.put_off == nodes.new_object, "once");
  }
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
