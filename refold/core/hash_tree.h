// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tree of hashes that BLAKE3 makes of an object on the way to its id. Kept
// beside the object it proves any part of it against the id, without the rest:
// so no byte has to be given out unchecked (DESIGN.md, "Every read is
// checked"). It needs no trust itself. A tree that is damaged proves nothing,
// and is made again from the object.
//
// The leaves are parts of kPartBytes, not BLAKE3's own of 1 KiB, and each node
// above one hashes two. The kept tree has two hashes for each node:
//
//   magic, id, size       kTreeHeaderBytes
//   the hash of each part
//   the hash of each two of those, and of what is left over as it is
//   ... and so on up to the two under the id
#ifndef REFOLD_CORE_HASH_TREE_H_
#define REFOLD_CORE_HASH_TREE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"

namespace refold {

// A power of two. A kept tree is of this size of parts, so another one needs
// another form of the store.
inline constexpr size_t kPartBytes = size_t{256} << 10;

using NodeHash = std::array<uint8_t, 32>;

// How many parts an object of `size` bytes has: 1 for an empty one.
uint64_t PartsOf(uint64_t size);
// Whether the object needs a kept tree. The id is the hash of a single part.
bool HasTree(uint64_t size);
// How many bytes TreeHasher::Tree::kept has. 0 without a tree.
uint64_t TreeBytes(uint64_t size);

// Hashes an object that comes in blocks of any size, in their order.
class TreeHasher {
 public:
  void Update(std::span<const uint8_t> data);

  // Of all bytes so far.
  struct Tree {
    ObjectId id;
    // What is kept. Empty if the object needs none.
    std::string kept;
  };
  Tree Finish() const;

 private:
  uint64_t size_ = 0;
  // The hashes of the parts that are followed by another byte.
  std::vector<NodeHash> parts_;
  // What follows them, a whole part at most.
  std::vector<uint8_t> last_;
};

// Proves parts of the object `id` that has `size` bytes. `tree` is what is
// kept, and null for an object that needs none.
class PartChecker {
 public:
  // kDataLoss if the tree is not one of an object with this id and size.
  static absl::StatusOr<PartChecker> Create(const ObjectId &id, uint64_t size,
                                            std::unique_ptr<const Bytes> tree);

  // OK only if `data` is all of part `part` of the object.
  // kDataLoss for other bytes, and kFailedPrecondition if the tree is damaged,
  // so that nothing is known.
  absl::Status Check(uint64_t part, std::span<const uint8_t> data) const;

 private:
  PartChecker(const ObjectId &id, uint64_t size,
              std::unique_ptr<const Bytes> tree)
      : id_(id), size_(size), tree_(std::move(tree)) {}

  // By way of the nodes between it and the id, each proven by the one above.
  absl::StatusOr<NodeHash> HashOf(uint64_t part) const;

  ObjectId id_;
  uint64_t size_;
  std::unique_ptr<const Bytes> tree_;
};

}  // namespace refold

#endif  // REFOLD_CORE_HASH_TREE_H_
