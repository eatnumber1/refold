// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Looks for better forms of what a store has, and takes them (DESIGN.md,
// "Better compression in later versions").
#ifndef REFOLD_UPGRADE_H_
#define REFOLD_UPGRADE_H_

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/read_limits.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {

// A way to find a form of an object.
struct Candidate {
  std::string name;
  // Goes up when it may find a smaller form than before of any object, and then
  // all are tried again.
  uint32_t number = 0;
  // A plan that makes the object that has these bytes, or nullopt. Whether it
  // is right and any smaller is looked at by who asks. `bytes` outlive
  // `scratch`, and that outlives the plan.
  std::function<absl::StatusOr<std::optional<ObjectPlan>>(const Bytes &bytes,
                                                          Scratch &scratch)>
      plan;
  // With kDeep it is only for what no normal root needs.
  Mode mode = Mode::kNormal;
};
std::vector<Candidate> AllCandidates();

struct UpgradeOptions {
  // A directory with room for what is made, in files without a name.
  std::string scratch = {};
  // Whether to take the better forms. If not, they are made and compared all
  // the same, and nothing is changed or noted.
  bool apply = false;
  // Only for what these roots need, or for all if there are none.
  std::vector<ObjectId> roots = {};
  // What would be done if these roots had another mode than the store says.
  Store::Modes modes = {};
  // No form is taken that would take longer to read.
  ReadLimits limits = {};
};

struct Upgraded {
  ObjectId id;
  // How many bytes fewer the store has with the new form, once Store::Free has
  // removed what that makes needless. 0 if no smaller one was found.
  uint64_t saved = 0;
  // Or how many more. A normal root needs the object, which was deep, and no
  // form of constant cost is as small. Or, up to a thousandth of its own: an
  // object that was stored whole is taken apart for large files that others may
  // have too.
  uint64_t added = 0;
  // Of the candidate whose form that is. Empty if the object is stored as it
  // is.
  std::string candidate;
  // An error if the store could not note what was tried. The form was taken all
  // the same, and the object is tried again by the next call.
  absl::Status noted;
};

// The needed objects that some candidate was not tried on, or that are deep and
// that a normal root needs, with how many bytes the store has for each, those
// first that are made of others. Not those that are only files outside. Of
// `options`, the roots and the modes count.
struct Untried {
  ObjectId id;
  uint64_t bytes = 0;
};
absl::StatusOr<std::vector<Untried>> FindUntried(
    const Store &store, const std::vector<Candidate> &candidates,
    const UpgradeOptions &options = {});

// Tries the candidates on each of those objects, one after another, and takes
// the smallest form, if the store gets smaller by it, or one that `added` tells
// of. The store proves it as in every commit, and keeps the former form
// (Store::Undo). An object that is no longer needed by then is passed over, and
// so is one that was part of the plan of another.
//
// An object that a normal root needs, and that a function of the deep archive
// makes, gets the smallest form of the normal candidates, or its own bytes and
// no recipe, though that is larger. That may be one that got deep by the same
// call, and is then reported twice.
//
// It may be stopped at any time and called again. `report` gets each object
// that was tried, or the error that it met: then the object stays as it is, and
// is tried again by the next call. Stops at the first error of `report`.
absl::Status Upgrade(
    Store &store, const std::vector<Candidate> &candidates,
    const UpgradeOptions &options,
    absl::FunctionRef<absl::Status(const ObjectId &id,
                                   const absl::StatusOr<Upgraded> &result)>
        report);

}  // namespace refold

#endif  // REFOLD_UPGRADE_H_
