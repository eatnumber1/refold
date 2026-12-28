// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What is made on the way to a plan.
#ifndef REFOLD_SCRATCH_H_
#define REFOLD_SCRATCH_H_

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/pieces.h"
#include "refold/general_pack.h"
#include "refold/opened_objects.h"
#include "refold/packed_objects.h"
#include "refold/scratch_file.h"
#include "refold/xz_blocks.h"

namespace refold {

// How much an archive or a disc of `size` bytes may unpack to, unless its owner
// says otherwise. The image of a GameCube disc has 1.4 GB, however short its
// GCZ is.
constexpr uint64_t MostUnpacked(uint64_t size) {
  return (uint64_t{1} << 31) + 100 * size;
}

// It owns all that is made for a plan, so the plan and all that it speaks of go
// before this does, and what they were made from, such as the file to be
// planned, goes after it. It is for one thread.
class Scratch {
 public:
  // Its file is in `directory`. `most_unpacked` is for TakeUnpacked. `mode`
  // says which forms ObjectPlan::Pack may take.
  static absl::StatusOr<std::unique_ptr<Scratch>> Make(
      std::string directory, uint64_t most_unpacked, Mode mode = Mode::kNormal);
  // For the file that `packed` has begun, and in the same file as that, with
  // its Computing. What it knows is not packed anew.
  Scratch(PackedObjects &packed, uint64_t most_unpacked, Mode mode)
      : Scratch(nullptr, packed.file(), nullptr, packed.computing(),
                most_unpacked, &packed, mode) {}
  Scratch(const Scratch &) = delete;
  Scratch &operator=(const Scratch &) = delete;

  // What `write` makes in the empty file that it gets.
  absl::StatusOr<const Bytes *absl_nonnull> MakeFile(
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
    return file_.Add(write);
  }
  // Those that are made in memory, or read what is elsewhere.
  OpenedObjects &objects() { return objects_; }

  // The function, or another one of its name and version that is here already:
  // one for all plans, as some keep much of what they unpacked.
  const Function *absl_nonnull Keep(std::unique_ptr<const Function> function);

  // Counts bytes that an archive unpacks to. False if there would be more than
  // `most_unpacked` of them: an archive of a few bytes may unpack to more than
  // any disk has, and archives inside it are unpacked too.
  bool TakeUnpacked(uint64_t bytes);

  const Function *absl_nonnull unxz() const { return unxz_.get(); }
  // The same for the deep archive.
  const Function *absl_nonnull general() const { return general_.get(); }

  // What packs on several cores at once.
  Computing &computing() const { return computing_; }

  Mode mode() const { return mode_; }

  // While one of these is there, all that is planned is packed again for each
  // read of what is above it, whatever planner is between.
  class PackedAbove {
   public:
    explicit PackedAbove(Scratch &scratch) : scratch_(scratch) {
      ++scratch_.packers_above_;
    }
    PackedAbove(const PackedAbove &) = delete;
    PackedAbove &operator=(const PackedAbove &) = delete;
    ~PackedAbove() { --scratch_.packers_above_; }

   private:
    Scratch &scratch_;
  };
  bool is_packed_above() const { return packers_above_ != 0; }

  // What TakeUnpacked would still allow.
  uint64_t unpacked_left() const { return unpacked_left_; }

  // What was packed before, or nullptr.
  PackedObjects *absl_nullable packed() const { return packed_; }

 private:
  Scratch(std::unique_ptr<ScratchFile> own_file, ScratchFile &file,
          absl_nullable std::unique_ptr<Computing> own_computing,
          Computing &computing,
          uint64_t most_unpacked, PackedObjects *absl_nullable packed,
          Mode mode)
      : own_file_(std::move(own_file)),
        file_(file),
        own_computing_(std::move(own_computing)),
        computing_(computing),
        unpacked_left_(most_unpacked),
        packed_(packed),
        mode_(mode) {}

  // Null if the file is that of packed_.
  std::unique_ptr<ScratchFile> own_file_;
  ScratchFile &file_;
  // Null if it is that of packed_.
  absl_nullable std::unique_ptr<Computing> own_computing_;
  Computing &computing_;
  uint64_t unpacked_left_;
  PackedObjects *absl_nullable packed_;
  const Mode mode_;
  std::unique_ptr<const Function> unxz_ = UnxzFunction();
  std::unique_ptr<const Function> general_ = GeneralDeepPackFunction();
  // By name and version.
  absl::flat_hash_map<std::pair<std::string, uint32_t>,
                      std::unique_ptr<const Function>>
      functions_;
  OpenedObjects objects_;
  int packers_above_ = 0;
};

}  // namespace refold

#endif  // REFOLD_SCRATCH_H_
