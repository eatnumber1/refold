// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Has files share the space of what is the same in them, as reflinks do.
#ifndef REFOLD_SHARE_EXTENTS_H_
#define REFOLD_SHARE_EXTENTS_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"
#include "refold/hash.h"

namespace refold {

// For the files of a tree that are written one after another. Each block of
// 64 KiB, or less at the end of a stretch of data, that an earlier file of the
// same group has too, at any multiple of 64 KiB, gets the extents of that one.
// No byte changes: the file system compares them.
//
// For each regular file: Start, Add for all of its bytes in their order, and,
// once they are written, Share.
class ExtentSharer {
 public:
  using Opener =
      absl::FunctionRef<absl::StatusOr<bedrock::FileDescriptor>(size_t node)>;

  explicit ExtentSharer(const Tree &tree);

  // The next file, open for writing, which is `node` of the tree.
  void Start(const bedrock::FileDescriptor &file, const Inode &inode,
             size_t node);
  void Add(uint64_t offset, std::span<const uint8_t> bytes);
  // Until this, no other file gets extents of this one. `open` gives an earlier
  // file of the group to read, and its error is returned. What the file system
  // does not share stays as it is.
  absl::Status Share(const bedrock::FileDescriptor &file, Opener open);

 private:
  // The first bytes of a BLAKE3: the file system finds it if two are the same
  // by chance.
  using Hash = uint64_t;
  struct Place {
    size_t node = 0;
    uint64_t offset = 0;
    bool operator==(const Place &) const = default;
    template <typename H>
    friend H AbslHashValue(H state, const Place &place) {
      return H::combine(std::move(state), place.node, place.offset);
    }
  };
  struct Group {
    // Files that were not started yet.
    uint64_t left = 0;
    // Of the blocks of the files that were written, without those that were
    // found in an earlier one: where the last one with a hash is, and the hash
    // of each.
    absl::flat_hash_map<Hash, Place> places;
    absl::flat_hash_map<Place, Hash> hashes;
  };
  // `size` bytes at `offset`, which are at `from` too.
  struct Match {
    uint64_t offset = 0;
    uint64_t size = 0;
    Place from;
  };

  void EndBlock(uint64_t end);

  absl::flat_hash_map<uint64_t, Group> groups_;
  // Whether the file system can share extents, once it was asked.
  std::optional<bool> is_possible_;

  // The file at hand, and its group if it has one that matters.
  Group *absl_nullable group_ = nullptr;
  uint64_t group_number_ = 0;
  size_t node_ = 0;
  std::vector<Stretch> data_;
  // The first stretch that ends behind what was added.
  size_t next_ = 0;
  // The block at hand.
  uint64_t block_ = 0;
  Blake3 hash_;
  // What earlier files have too, in order, the places that this was found at by
  // hash alone, and the other blocks.
  std::vector<Match> matches_;
  absl::flat_hash_set<Place> used_;
  std::vector<std::pair<Hash, uint64_t>> new_;
};

}  // namespace refold

#endif  // REFOLD_SHARE_EXTENTS_H_
