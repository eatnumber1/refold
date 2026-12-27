// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/object_plan.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"
#include "refold/core/recipe.h"
#include "refold/file_bytes.h"
#include "refold/planner.h"
#include "refold/store.h"

namespace refold {

absl::StatusOr<std::shared_ptr<const Bytes>> ObjectPlan::MakeFile(
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write)
    const {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, scratch_,
                                O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  RETURN_IF_ERROR(write(file));
  return BytesOfFile(std::move(file));
}

absl::StatusOr<ObjectId> ObjectPlan::Keep(std::shared_ptr<const Bytes> bytes) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  uint64_t size = bytes->size();
  if (!made_ids_.contains(id) && kept_.emplace(id, std::move(bytes)).second) {
    stored_bytes_ += size;
  }
  return id;
}

absl::StatusOr<ObjectId> ObjectPlan::Make(
    Making making, std::shared_ptr<const Bytes> original) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*original));
  if (kept_.contains(id) || made_ids_.contains(id)) return id;
  Conversion conversion = ConversionOf(id, original, making);
  stored_bytes_ += EncodeRecipe(conversion.recipe).size();
  made_ids_.insert(id);
  made_.push_back({.making = std::move(making),
                   .original = std::move(original),
                   .conversion = std::move(conversion)});
  return id;
}

void ObjectPlan::Add(ObjectPlan other) {
  for (auto &[id, bytes] : other.kept_) {
    uint64_t size = bytes->size();
    if (!made_ids_.contains(id) && kept_.emplace(id, std::move(bytes)).second) {
      stored_bytes_ += size;
    }
  }
  for (Made &made : other.made_) {
    const Recipe &recipe = made.conversion.recipe;
    if (kept_.contains(recipe.object) ||
        !made_ids_.insert(recipe.object).second) {
      continue;
    }
    stored_bytes_ += EncodeRecipe(recipe).size();
    made_.push_back(std::move(made));
  }
}

absl::Status ObjectPlan::Try() const {
  absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>> objects = kept_;
  std::vector<uint8_t> room(size_t{1} << 21);
  for (const Made &made : made_) {
    std::vector<std::shared_ptr<const Bytes>> inputs;
    for (const ObjectId &id : made.making.inputs) {
      auto input = objects.find(id);
      if (input == objects.end()) {
        return absl::InvalidArgumentError("A plan needs an unknown object");
      }
      inputs.push_back(input->second);
    }
    ASSIGN_OR_RETURN(
        std::shared_ptr<const Bytes> rebuilt,
        made.making.function->Open(made.making.parameters, std::move(inputs)));
    Comparison comparison = Compare(*made.original, *rebuilt, room);
    if (!comparison.same.has_value()) {
      RETURN_IF_ERROR(comparison.original);
      return comparison.rebuilt;
    }
    objects[made.conversion.recipe.object] = std::move(rebuilt);
  }
  return absl::OkStatus();
}

absl::Status ObjectPlan::Commit(Store &store) const {
  for (const auto &[id, bytes] : kept_) {
    ASSIGN_OR_RETURN(ObjectId stored, store.Put(*bytes));
    if (stored != id) {
      return absl::AbortedError("a file changed as it was read");
    }
  }
  std::vector<Conversion> conversions;
  for (const Made &made : made_) {
    conversions.push_back(made.conversion);
  }
  return store.Commit(conversions);
}

}  // namespace refold
