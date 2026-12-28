// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Chooses how the contents of a container are stored: each in the best form for
// what it is (DESIGN.md, "Recompression").
#ifndef REFOLD_CONTENTS_H_
#define REFOLD_CONTENTS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/disc_forms.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

// Whether a file of this name describes a disc: .cue, .gdi or .ccd.
bool IsSheet(std::string_view name);

struct Content {
  // With its directories, as the container has it. It says which files are
  // those of one disc, and which are like each other. It need not be unique.
  std::string name;
  std::shared_ptr<const Bytes> bytes;
  // Whether a reader of the container needs it between all the others, as the
  // headers. It is then packed apart, so that it does not take their place in
  // memory.
  bool is_read_throughout = false;
  // If it is not 0, it is sound of so many channels, 1 or 2: samples of 16
  // bits, the lower byte first, of all channels in turn.
  size_t sound_channels = 0;
  // Whether parts of it are elsewhere, so that places in it are not those that
  // it speaks of.
  bool has_gaps = false;
  // Whether it is what an archive or a stream unpacks to, and is packed again
  // for each read of that. What is inside it is then too
  // (Scratch::PackedAbove).
  bool is_packed_above = false;
};

// Of things that are to be packed together, given in the order in which they
// are read: which go into one group, and in which order. A group is of things
// that follow each other, and no longer than `most_bytes` unless it is of one
// thing. In it like is beside like, by the names. So whoever reads the
// container from front to back reads one group after another.
struct Packable {
  std::string_view name;
  uint64_t size = 0;
};
std::vector<std::vector<size_t>> PackingGroups(std::span<const Packable> things,
                                               uint64_t most_bytes);

// Plans one of the contents that is a container itself, in a plan of its own,
// or several that may be the volumes of one rar archive, in their order.
// nullopt if it is none, or if several are no smaller than each planned alone.
// Whether a plan of one is any smaller is not its concern.
using ContainerPlanner =
    absl::FunctionRef<absl::StatusOr<std::optional<ObjectPlan>>(
        std::span<const Content> volumes)>;

// The image of a disc in another form than a CHD.
struct DiscImage {
  // Makes the object `id`.
  ObjectPlan plan;
  ObjectId id;
};
// Plans the image of `forms` as any other content, by what it is, and if that
// is smaller than the CHD, makes the pieces of its files those of kImage.
// nullopt if the CHD is no larger, or nothing is made from one. `bytes_of`
// gives the files, by their index in the forms.
absl::StatusOr<std::optional<DiscImage>> PlanDiscImage(
    DiscForms &forms,
    absl::FunctionRef<std::shared_ptr<const Bytes>(size_t)> bytes_of,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_container);

// Plans the object that has all the contents, one after another, and returns
// its id. The CD images whose sheets are among them become CHDs, or what
// PlanDiscImage makes of them. Sound is planned by `plan_container`, and so are
// containers where that makes them smaller. The rest is packed together, like
// beside like.
absl::StatusOr<ObjectId> PlanContents(ObjectPlan &plan,
                                      std::span<const Content> contents,
                                      ContainerPlanner plan_container);

}  // namespace refold

#endif  // REFOLD_CONTENTS_H_
