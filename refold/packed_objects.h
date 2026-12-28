// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What objects were packed to before. The strongest packing of a disc takes
// many minutes, and the next file is often another form of the same disc.
#ifndef REFOLD_PACKED_OBJECTS_H_
#define REFOLD_PACKED_OBJECTS_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/scratch_file.h"

namespace refold {

// It is for one thread. Nothing here is proof that an object comes out of what
// it was packed to: whoever uses that compares the two, as Try and Commit of an
// ObjectPlan do.
class PackedObjects {
 public:
  // The one input that a store makes the object from by the function of this
  // name, or nullptr. An error if not all of it can be read.
  using FindStored = std::function<absl::StatusOr<std::unique_ptr<const Bytes>>(
      std::string_view function, const ObjectId &id)>;

  // Before each file to be planned. What the file before it was packed to is
  // still known, and nothing older: it takes room on the disk, in `directory`.
  absl::Status BeginFile(std::string directory, FindStored find_stored);

  // Where what is made for this file lies, until the next BeginFile. After the
  // first one.
  ScratchFile &file() { return *file_; }
  // What packs on several cores at once, for all files. After the first
  // BeginFile.
  Computing &computing() { return *computing_; }

  // What the object was packed to for the function of this name, or nullptr. It
  // is in file(). An error is taken for nothing found: the object can be packed
  // again.
  const Bytes *absl_nullable Find(std::string_view function,
                                  const ObjectId &id);

  // Takes what an object of `size` bytes was just packed to, which is in
  // file().
  void Note(std::string_view function, const ObjectId &id, uint64_t size,
            const Bytes &packed);

  // How many bytes were packed for this file, and not found. Those that were
  // packed for two functions count twice.
  uint64_t packed_bytes() const { return packed_bytes_; }

 private:
  // By the name of the function and the object.
  using Objects = absl::flat_hash_map<std::pair<std::string, ObjectId>,
                                      const Bytes *absl_nonnull>;

  FindStored find_stored_;
  absl_nullable std::unique_ptr<Computing> computing_;
  std::unique_ptr<ScratchFile> file_before_;
  std::unique_ptr<ScratchFile> file_;
  // In file_before_.
  Objects before_;
  // In file_.
  Objects now_;
  uint64_t packed_bytes_ = 0;
};

}  // namespace refold

#endif  // REFOLD_PACKED_OBJECTS_H_
