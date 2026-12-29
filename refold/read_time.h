// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How long a read of an object takes, before anything is stored. It is
// calculated from what each chunk is made of, and never timed: the same plan
// gives the same numbers on every machine (docs/performance.md).
#ifndef REFOLD_READ_TIME_H_
#define REFOLD_READ_TIME_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/form_works.h"
#include "refold/read_limits.h"

namespace refold {

// How an object is made, or that it is stored as it is.
struct HowMade {
  // Null if it is stored as it is.
  const Function *absl_nullable function = nullptr;
  std::string_view parameters;
  std::span<const ObjectId> inputs;
  const Bytes *absl_nonnull bytes;
};

// Of the objects that `find` knows, which must stay as they are. It is for one
// thread.
class ReadTimes {
 public:
  using Finder = absl::FunctionRef<absl::StatusOr<HowMade>(const ObjectId &)>;

  // `find` and `works`, one for each function, must outlive it.
  ReadTimes(Finder find, const ReadLimits &limits,
            std::span<const FormWork> works = FormWorks());
  ~ReadTimes();
  ReadTimes(const ReadTimes &) = delete;
  ReadTimes &operator=(const ReadTimes &) = delete;

  // Of the longest wait for a part that the store reads at once.
  absl::StatusOr<double> Slowest(const ObjectId &id);
  // Objects to store in another way, so that no read of this one takes longer
  // than the limits. What alone takes too long is among them. For what is too
  // slow only as a whole they are those that take the most, of what is made of
  // nothing else first, and no more than it needs. Their new forms take time
  // too, so there may be others afterwards.
  absl::StatusOr<absl::flat_hash_set<ObjectId>> TooSlow(const ObjectId &id);

 private:
  struct Range {
    uint64_t begin = 0;
    uint64_t end = 0;
  };
  struct Part {
    Range out;
    Range contents;
    Range record;
  };
  // Of an object, those before `end` from `begin` on, which are made at the
  // same time. kOpening is no part, but what has to be read before any.
  struct Call {
    ObjectId id;
    uint64_t begin = 0;
    uint64_t end = 0;

    friend bool operator==(const Call &, const Call &) = default;
  };
  static constexpr uint64_t kOpening = uint64_t{1} << 63;
  // What a part is made from, one call after another, and its own work.
  struct Needs {
    std::vector<Call> calls = {};
    double seconds = 0;
    bool plays = false;
    // Whether it is too large to be made at the same time as others.
    bool is_alone = false;
  };
  struct Opened;
  class Reader;

  absl::StatusOr<const FormWork *absl_nonnull> WorkOf(
      const Function &function) const;
  absl::StatusOr<Opened *absl_nonnull> Open(const ObjectId &id);
  absl::Status OpenFunction(Opened &opened);
  // Adds what was read of the inputs since the last time, and says how much
  // that was.
  absl::StatusOr<uint64_t> CollectNoted(const Opened &opened,
                                        std::vector<Call> &calls);
  absl::StatusOr<Part> PartOf(const Opened &opened, uint64_t index) const;
  // The short number behind `before` others that begin `offset` bytes into the
  // record of a chunk.
  static absl::StatusOr<uint64_t> NumberInRecord(const Opened &opened,
                                                 const Part &part,
                                                 uint64_t offset,
                                                 size_t before);
  // What a chunk takes for the blocks of a JPEG, and the numbers of these.
  static absl::StatusOr<double> JpegStepsOf(const Opened &opened,
                                            const Part &part);
  // Adds what a read of `range` makes, but not what that needs.
  absl::Status Collect(const ObjectId &id, Range range,
                       std::vector<Call> &calls);
  // The same for an input of another object.
  absl::Status CollectChecked(const ObjectId &id, Range range,
                              std::vector<Call> &calls);
  // Adds what this part is made from. How many bytes of contents that is.
  absl::StatusOr<uint64_t> CollectNeeds(const Opened &opened, const Part &part,
                                        std::vector<Call> &calls);
  absl::StatusOr<const Needs *absl_nonnull> NeedsOf(const ObjectId &id,
                                                    uint64_t index);
  // Adds to `named` what has to go for this read to be within the limits.
  absl::Status Blame(std::span<const Call> read,
                     absl::flat_hash_set<ObjectId> &named);
  // Calls `use` with what each read needs that the store may do.
  absl::Status ForEachRead(
      const ObjectId &id,
      absl::FunctionRef<absl::Status(std::span<const Call>)> use);

  Finder find_;
  const ReadLimits limits_;
  const std::span<const FormWork> works_;
  absl::flat_hash_map<ObjectId, std::unique_ptr<Opened>> opened_;
};

}  // namespace refold

#endif  // REFOLD_READ_TIME_H_
