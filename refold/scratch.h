// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Room on a disk for what is made on the way to a plan.
#ifndef REFOLD_SCRATCH_H_
#define REFOLD_SCRATCH_H_

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/pieces.h"
#include "refold/general_pack.h"
#include "refold/packed_objects.h"
#include "refold/xz_blocks.h"

namespace refold {

// How much an archive or a disc of `size` bytes may unpack to, unless its owner
// says otherwise. The image of a GameCube disc has 1.4 GB, however short its
// GCZ is.
constexpr uint64_t MostUnpacked(uint64_t size) {
  return (uint64_t{1} << 31) + 100 * size;
}

// All that is made lies in one file without a name, so that any number of
// things take one descriptor. It is for one thread.
class Scratch : public std::enable_shared_from_this<Scratch> {
 public:
  // The file is in `directory`. `most_unpacked` is for TakeUnpacked. Without
  // `packed`, everything is packed anew. It has bytes that keep the scratch, so
  // the scratch does not keep it: it has to be there while anything is planned.
  // `mode` says which forms ObjectPlan::Pack may take.
  static absl::StatusOr<std::shared_ptr<Scratch>> Make(
      std::string directory, uint64_t most_unpacked,
      PackedObjects *packed = nullptr, Mode mode = Mode::kNormal);

  // What `write` makes in the empty file that it gets. The bytes stay as long
  // as something has them, or this.
  absl::StatusOr<std::shared_ptr<const Bytes>> MakeFile(
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write);

  // Counts bytes that an archive unpacks to. False if there would be more than
  // `most_unpacked` of them: an archive of a few bytes may unpack to more than
  // any disk has, and archives inside it are unpacked too.
  bool TakeUnpacked(uint64_t bytes);

  // One for all plans, as each keeps up to 256 MiB of what it unpacked.
  const std::shared_ptr<const Function> &unxz() const { return unxz_; }

  // The same for the deep archive.
  const std::shared_ptr<const Function> &general() const { return general_; }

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
  PackedObjects *packed() const { return packed_; }

 private:
  Scratch(std::string directory, uint64_t most_unpacked, PackedObjects *packed,
          Mode mode, bedrock::FileDescriptor file)
      : directory_(std::move(directory)),
        unpacked_left_(most_unpacked),
        packed_(packed),
        mode_(mode),
        file_(std::move(file)) {}

  const std::string directory_;
  uint64_t unpacked_left_;
  PackedObjects *packed_;
  const Mode mode_;
  std::shared_ptr<const Function> unxz_ = UnxzFunction();
  std::shared_ptr<const Function> general_ = GeneralDeepPackFunction();
  bedrock::FileDescriptor file_;
  uint64_t size_ = 0;
  int packers_above_ = 0;
};

}  // namespace refold

#endif  // REFOLD_SCRATCH_H_
