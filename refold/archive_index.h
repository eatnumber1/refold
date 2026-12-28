// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What archives have in them, by content: so a file is found in one whatever
// the archive calls it.
#ifndef REFOLD_ARCHIVE_INDEX_H_
#define REFOLD_ARCHIVE_INDEX_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/archive_7z.h"
#include "refold/checkpoints.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/opened_objects.h"
#include "refold/rar_archive.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/zip_archive.h"

namespace refold {

class ArchiveIndex {
 public:
  // `scratch` is as in AllFunctions. What is unpacked together and is longer
  // than `spacing`, or takes longer to unpack, gets checkpoints, so that no
  // read has to unpack much more. `spacing.bytes`
  // is not 0.
  explicit ArchiveIndex(const std::string &scratch,
                        const CheckpointSpacing &spacing = {});

  struct Archive {
    // As it was given to Add.
    std::string name;
    std::unique_ptr<const Bytes> bytes;
    ObjectId id;
    // What in it cannot be read, and why. "member 2" is the third one, in the
    // order in which they lie in the archive or the block.
    std::vector<std::string> problems;
  };

  // Whether the bytes begin as an archive does: 7z, zip or rar.
  static absl::StatusOr<bool> IsArchive(const Bytes &bytes);

  // Unpacks all that is in it, and in the archives in it. What is damaged or
  // unknown is one of its problems and does not keep the rest from being found.
  // `bytes` is kept. A volume of a rar archive waits for the others, which are
  // known by their names (VolumeSet).
  absl::Status Add(std::string name, std::unique_ptr<const Bytes> bytes);
  // Reads the archives whose volumes wait. To be called after the last Add.
  void ReadVolumes();

  // In the order in which they were added.
  const std::vector<Archive> &archives() const { return archives_; }

  // Whether an archive has a member with these bytes or is made of them. An
  // empty member is not one.
  bool Has(const ObjectId &id) const { return objects_.contains(id); }
  // Which one, as an index into archives(), and of several volumes the first
  // that has some of it. `id` is one that it has.
  size_t ArchiveOf(const ObjectId &id) const { return objects_.at(id).archive; }

  // All that Has is true of, each after what it is made from.
  const std::vector<ObjectId> &objects() const { return order_; }

  struct Plan {
    // The archives that `wanted` is made from, as indexes into archives().
    std::vector<size_t> archives;
    // What else they are made from, which the store has to have as it is: the
    // checkpoints, packed. The index has them.
    std::vector<const Bytes *absl_nonnull> kept;
    // For Store::Commit.
    std::vector<Conversion> conversions;
  };
  // How the store makes `wanted`, of which Has was true. `prove_whole` is
  // called once, with them and with the blocks that they are in: those that it
  // returns stay as the store has them. The files of one block are together, so
  // that it is unpacked once.
  // Blocks that need checkpoints are unpacked once more.
  using IdSet = absl::flat_hash_set<ObjectId>;
  absl::StatusOr<Plan> PlanOf(
      const IdSet &wanted,
      absl::FunctionRef<absl::StatusOr<IdSet>(const IdSet &ids)> prove_whole);

  // Why no archive has `content`, which Has does not know: that one which
  // cannot be read says that it has a file of this size and CRC-32, or that
  // none is known.
  absl::StatusOr<std::string> WhyMissing(const Bytes &content) const;

 private:
  // How to make the checkpoints of a block, and another version of its function
  // that needs them behind the same inputs.
  struct Checkpointer {
    std::unique_ptr<const Function> function;
    absl::StatusOr<std::vector<uint64_t>> (*absl_nonnull write)(
        std::string_view parameters, Inputs inputs,
        const CheckpointSpacing &spacing, const bedrock::FileDescriptor &out);
  };
  // How an object is made from others.
  struct Way {
    // Null for an archive itself. One of those below.
    const Function *absl_nullable function = nullptr;
    std::string parameters;
    std::vector<ObjectId> inputs;
    // Null for what needs no checkpoints.
    const Checkpointer *absl_nullable checkpointer = nullptr;
  };
  struct Object {
    size_t archive = 0;
    uint64_t size = 0;
    Way way;
  };
  // An archive that is being read, whether one of archives_ or in one.
  struct Place {
    // What to call it in a problem.
    std::string name;
    ObjectId id;
    const Bytes *absl_nonnull bytes;
    // Which of archives_ it is or is in.
    size_t archive = 0;
    int depth = 0;
    // What its bytes lie in if that was unpacked into a file (refold/spool.h).
    // Many may lie in one.
    const Bytes *absl_nullable spool = nullptr;
  };
  // A volume of a rar archive that waits for the others beside it.
  struct Volume {
    Place place;
    // VolumeSet of its name.
    uint64_t set = 0;
  };
  struct Volumes {
    std::vector<Volume> all;
    // What they lie in.
    absl::flat_hash_set<const Bytes *absl_nonnull> spools;
    // It owns that, and their bytes, but for those that are archives_.
    std::vector<OpenedObjects> opened;
  };
  // Bytes that members lie in, one after another from `begin` on.
  struct Unpacked {
    // What was opened to read them, if anything.
    OpenedObjects opened;
    const Bytes *absl_nonnull bytes;
    uint64_t begin = 0;
    // How to make the first bytes of them, up to a size; null if they are the
    // archive's own.
    std::function<Way(uint64_t size)> way = nullptr;
    // Whether they lie in a file of their own.
    bool is_spool = false;
  };
  // A member that cannot be read.
  struct Lost {
    std::optional<uint32_t> crc32;
    std::string why;
  };

  // Adds what is made in this way, unless it is known already.
  void AddObject(const ObjectId &id, uint64_t size, Way way);
  void AddNew(const ObjectId &id, Object object);
  bool NeedsCheckpoints(uint64_t size, double seconds) const {
    return size > spacing_.bytes || seconds > spacing_.seconds;
  }

  // For one call of PlanOf.
  struct Planning {
    Plan plan;
    // Those that plan.conversions makes. Two blocks may have the same.
    IdSet checkpoints;
    // What was made to read it. Each may be an open file, and all that it
    // unpacks to on the disk. What is in one archive follows each other, so few
    // are needed again.
    KeptObjects opened{/*most=*/32};
  };
  // `lent` gets what must be there while they are read.
  absl::StatusOr<const Bytes *absl_nonnull> Open(const ObjectId &id,
                                                 Planning &planning,
                                                 OpenedObjects &lent) const;
  absl::StatusOr<std::vector<const Bytes *absl_nonnull>> OpenInputs(
      const Way &way, Planning &planning, OpenedObjects &lent) const;
  // Adds how the store makes the object, with checkpoints if it needs them.
  absl::Status AddConversions(const ObjectId &id, Planning &planning);
  // `place` is that of the archive, and `where` the part of it.
  void AddProblem(const Place &place, const std::string &where,
                  const absl::Status &why);
  void Lose(const Place &place, const Member &member, const std::string &where,
            const absl::Status &why);

  // `set` is VolumeSet of its name. One of several volumes is added to
  // `waiting` instead.
  absl::Status ReadArchive(const Place &place, uint64_t set, Volumes &waiting);
  absl::Status Read7z(const Place &place);
  absl::Status ReadZip(const Place &place);
  absl::Status ReadZipMember(const Place &place, const ZipMember &member,
                             const std::string &where, Volumes &waiting);
  absl::Status ReadBlock(const Place &place, const Block &block,
                         const std::string &where, Volumes &waiting);
  void ReadSets(const Volumes &waiting);
  // The volumes of one archive, in any order, of which some may be missing.
  absl::Status ReadRar(const std::vector<Place> &volumes);
  // Those that follow each other.
  absl::StatusOr<RarArchive> ReadRarStretch(const std::vector<Place> &volumes);
  absl::Status ReadRarMember(const std::vector<Place> &volumes,
                             const RarMember &member, const std::string &where,
                             Volumes &waiting);
  // Those from `begin` to before `end`, which need no other.
  absl::Status ReadRarGroup(const std::vector<Place> &volumes,
                            const RarArchive &archive, size_t begin, size_t end,
                            Volumes &waiting);
  absl::Status ReadMembers(const Place &place, Unpacked unpacked,
                           std::span<const Member> members,
                           const std::string &where, Volumes &waiting);

  const std::string directory_;
  const CheckpointSpacing spacing_;
  // For what is kept. Null before the first.
  std::unique_ptr<Scratch> scratch_;
  const std::unique_ptr<const Function> slice_;
  const std::unique_ptr<const Function> unpack_;
  const Checkpointer unpack_checkpointer_;
  const std::unique_ptr<const Function> gather_;
  const std::unique_ptr<const Function> unrar4_;
  const Checkpointer unrar4_checkpointer_;
  const std::unique_ptr<const Function> unrar5_;
  const Checkpointer unrar5_checkpointer_;
  std::vector<Archive> archives_;
  absl::flat_hash_map<ObjectId, Object> objects_;
  // Of archives_ themselves.
  Volumes waiting_;
  // The keys of objects_, each after its inputs.
  std::vector<ObjectId> order_;
  // The archives that were read, so that none is twice.
  absl::flat_hash_set<ObjectId> searched_;
  // The same of those in volumes.
  absl::flat_hash_set<std::vector<ObjectId>> searched_volumes_;
  // By size.
  absl::flat_hash_map<uint64_t, std::vector<Lost>> lost_;
};

}  // namespace refold

#endif  // REFOLD_ARCHIVE_INDEX_H_
