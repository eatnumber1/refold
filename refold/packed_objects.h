// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What objects were packed to before. The strongest packing of a disc takes
// many minutes, and the next file is often another form of the same disc.
#ifndef REFOLD_PACKED_OBJECTS_H_
#define REFOLD_PACKED_OBJECTS_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"

namespace refold {

// It is for one thread. Nothing here is proof that an object comes out of what
// it was packed to: whoever uses that compares the two, as Try and Commit of an
// ObjectPlan do.
class PackedObjects {
 public:
  // The .xz file that a store makes the object from, or nullptr. An error if
  // not all of it can be read.
  using FindStored = std::function<absl::StatusOr<std::shared_ptr<const Bytes>>(
      const ObjectId &id)>;

  // Makes a copy that keeps nothing of an earlier file, and no file open.
  using Copy = std::function<absl::StatusOr<std::shared_ptr<const Bytes>>(
      const Bytes &bytes)>;

  // Before each file to be planned. What the file before it was packed to is
  // still known, and nothing older: it takes room on the disk.
  void BeginFile(FindStored find_stored, Copy copy);

  // What the object was packed to, or nullptr. It is a copy, if
  // it is of the file before or of the store. An error is taken for nothing
  // found: the object can be packed again.
  std::shared_ptr<const Bytes> Find(const ObjectId &id);

  // Takes what an object of `size` bytes was just packed to.
  void Note(const ObjectId &id, uint64_t size,
            std::shared_ptr<const Bytes> packed);

  // How many bytes were packed for this file, and not found.
  uint64_t packed_bytes() const { return packed_bytes_; }

 private:
  using Objects = absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>>;

  FindStored find_stored_;
  Copy copy_;
  Objects before_;
  Objects now_;
  uint64_t packed_bytes_ = 0;
};

}  // namespace refold

#endif  // REFOLD_PACKED_OBJECTS_H_
