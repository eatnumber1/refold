// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The step of the search in refold/core/reach.h, apart from it so that its
// proof needs nothing else.
#ifndef REFOLD_CORE_REACH_STEP_H_
#define REFOLD_CORE_REACH_STEP_H_

namespace refold {

// One step of the search: it comes upon `id`. True if that is the `target`.
// Otherwise `id` is one of `nodes` afterwards, and if it is new, its own inputs
// are still to be looked at. `Nodes::Add` says whether the id was new.
template <typename Nodes, typename Id>
bool ComeUpon(Nodes &nodes, const Id &id, const Id &target) {
  if (id == target) return true;
  if (nodes.Add(id)) nodes.LookAtLater(id);
  return false;
}

}  // namespace refold

#endif  // REFOLD_CORE_REACH_STEP_H_
