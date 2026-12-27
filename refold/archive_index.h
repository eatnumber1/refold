// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What archives have in them, by content: so a file is found in one whatever
// the archive calls it.
#ifndef REFOLD_ARCHIVE_INDEX_H_
#define REFOLD_ARCHIVE_INDEX_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/archive_7z.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/store.h"
#include "refold/zip_archive.h"

namespace refold {

class ArchiveIndex {
 public:
  // `scratch` is as in AllFunctions.
  explicit ArchiveIndex(const std::string &scratch);

  struct Archive {
    // As it was given to Add.
    std::string name;
    std::shared_ptr<const Bytes> bytes;
    ObjectId id;
    // What in it cannot be read, and why. "member 2" is the third one, in the
    // order in which they lie in the archive or the block.
    std::vector<std::string> problems;
  };

  // Whether the bytes begin as an archive does: 7z, zip, or rar, which cannot
  // be read yet.
  static absl::StatusOr<bool> IsArchive(const Bytes &bytes);

  // Unpacks all that is in it, and in the archives in it. What is damaged or
  // unknown is one of its problems and does not keep the rest from being found.
  // `bytes` is kept.
  absl::Status Add(std::string name, std::shared_ptr<const Bytes> bytes);

  // In the order in which they were added.
  const std::vector<Archive> &archives() const { return archives_; }

  // Whether an archive has a member with these bytes or is made of them. An
  // empty member is not one.
  bool Has(const ObjectId &id) const { return objects_.contains(id); }
  // Which one, as an index into archives(). `id` is one that it has.
  size_t ArchiveOf(const ObjectId &id) const { return objects_.at(id).archive; }

  struct Plan {
    // The archives that `wanted` is made from, as indexes into archives().
    std::vector<size_t> archives;
    // For Store::Commit.
    std::vector<Conversion> conversions;
  };
  // How the store makes `wanted`, of which Has was true. `prove_whole` is
  // called once, with them and with the blocks that they are in: those that it
  // returns stay as the store has them. The files of one block are together, so
  // that it is unpacked once.
  using IdSet = absl::flat_hash_set<ObjectId>;
  absl::StatusOr<Plan> PlanOf(
      const IdSet &wanted,
      absl::FunctionRef<absl::StatusOr<IdSet>(const IdSet &ids)> prove_whole)
      const;

  // Why no archive has `content`, which Has does not know: that one which
  // cannot be read says that it has a file of this size and CRC-32, or that
  // none is known.
  absl::StatusOr<std::string> WhyMissing(const Bytes &content) const;

 private:
  struct Object {
    size_t archive = 0;
    uint64_t size = 0;
    // Of the archive itself, not used.
    std::shared_ptr<const Function> function;
    std::string parameters;
    ObjectId input;
  };
  // An archive that is being read, whether one of archives_ or in one.
  struct Place {
    // What to call it in a problem.
    std::string name;
    ObjectId id;
    std::shared_ptr<const Bytes> bytes;
    int depth = 0;
  };
  // A member that cannot be read.
  struct Lost {
    std::optional<uint32_t> crc32;
    std::string why;
  };

  // Adds what `function` makes of `input`, unless it is known already.
  void AddObject(const ObjectId &id, uint64_t size,
                 const std::shared_ptr<const Function> &function,
                 std::string parameters, const ObjectId &input);
  void AddProblem(const std::string &where, const absl::Status &why);
  void Lose(const Member &member, const std::string &where,
            const absl::Status &why);

  absl::Status ReadArchive(const Place &place);
  absl::Status Read7z(const Place &place);
  absl::Status ReadZip(const Place &place);
  absl::Status ReadZipMember(const Place &place, const ZipMember &member,
                             const std::string &where);
  absl::Status ReadBlock(const Place &place, const Block &block,
                         const std::string &where);

  std::shared_ptr<const Function> slice_;
  std::shared_ptr<const Function> unpack_;
  std::vector<Archive> archives_;
  absl::flat_hash_map<ObjectId, Object> objects_;
  // The keys of objects_, each after its input.
  std::vector<ObjectId> order_;
  // The archives that were read, so that none is twice.
  absl::flat_hash_set<ObjectId> searched_;
  // By size.
  absl::flat_hash_map<uint64_t, std::vector<Lost>> lost_;
};

}  // namespace refold

#endif  // REFOLD_ARCHIVE_INDEX_H_
