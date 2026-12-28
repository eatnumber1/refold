// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/object_plan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"
#include "refold/core/hash_tree.h"
#include "refold/core/mode.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/general_pack.h"
#include "refold/join_function.h"
#include "refold/opened_objects.h"
#include "refold/packed_objects.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/xz_blocks.h"

namespace refold {

absl::StatusOr<ObjectId> ObjectPlan::Keep(const Bytes &bytes) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(bytes));
  if (!made_ids_.contains(id) && kept_.emplace(id, &bytes).second) {
    stored_bytes_ += bytes.size();
  }
  return id;
}

absl::StatusOr<ObjectId> ObjectPlan::Make(Making making,
                                          const Bytes &original) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(original));
  if (Has(id)) return id;
  Conversion conversion = ConversionOf(id, original, making);
  size_t recipe_bytes = EncodeRecipe(conversion.recipe).size();
  // The store adds the version that proved it.
  if (recipe_bytes + kMostVersionBytes > kMostRecipeBytes) {
    return Keep(original);
  }
  stored_bytes_ += recipe_bytes;
  made_ids_.insert(id);
  made_.push_back(
      {.making = std::move(making), .conversion = std::move(conversion)});
  return id;
}

absl::StatusOr<ObjectId> ObjectPlan::Gather(std::span<const GatheredPart> parts,
                                            const std::vector<ObjectId> &inputs,
                                            const Bytes &original) {
  if (parts.size() <= kMostGatheredParts) {
    return Make({.function = scratch_->Keep(ShortGatherFunction()),
                 .parameters = ShortGatherParameters(parts),
                 .inputs = inputs},
                original);
  }
  std::vector<ObjectId> sections;
  uint64_t offset = 0;
  while (!parts.empty()) {
    std::vector<GatheredPart> section;
    // Only those that it needs.
    std::vector<ObjectId> needed;
    absl::flat_hash_map<size_t, size_t> places;
    uint64_t size = 0;
    size_t count = std::min(parts.size(), kMostGatheredParts);
    for (const GatheredPart &part : parts.first(count)) {
      auto [place, is_new] = places.emplace(part.input, needed.size());
      if (is_new) needed.push_back(inputs.at(part.input));
      section.push_back(
          {.input = place->second, .offset = part.offset, .size = part.size});
      size += part.size;
    }
    parts = parts.subspan(count);
    ASSIGN_OR_RETURN(const Bytes *bytes,
                     scratch_->objects().AddSlice(original, offset, size));
    offset += size;
    ASSIGN_OR_RETURN(sections.emplace_back(), Gather(section, needed, *bytes));
  }
  return Make({.function = scratch_->Keep(JoinFunction()),
               .parameters = "",
               .inputs = std::move(sections)},
              original);
}

absl::StatusOr<const Bytes *absl_nonnull> ObjectPlan::PackFor(
    const Function &function, const ObjectId &id, const Bytes &bytes,
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
  PackedObjects *before = scratch_->packed();
  if (before != nullptr) {
    const Bytes *known = before->Find(function.name(), id);
    if (known != nullptr) return known;
  }
  ASSIGN_OR_RETURN(const Bytes *packed, scratch_->MakeFile(write));
  if (before != nullptr) {
    before->Note(function.name(), id, bytes.size(), *packed);
  }
  return packed;
}

absl::StatusOr<ObjectId> ObjectPlan::Pack(const Bytes &bytes,
                                          std::span<const uint64_t> groups) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(bytes));
  if (Has(id)) return id;
  const Function *function = scratch_->unxz();
  ASSIGN_OR_RETURN(
      const Bytes *packed,
      PackFor(*function, id, bytes, [&](const bedrock::FileDescriptor &out) {
        return WriteXzBlocks(bytes, groups, out).status();
      }));
  if (scratch_->mode() == Mode::kDeep) {
    ASSIGN_OR_RETURN(const Bytes *general,
                     PackFor(*scratch_->general(), id, bytes,
                             [&](const bedrock::FileDescriptor &out) {
                               return WriteGeneralPack(bytes, {}, out).status();
                             }));
    if (general->size() < packed->size()) {
      packed = general;
      function = scratch_->general();
    }
  }
  if (packed->size() >= bytes.size()) return Keep(bytes);
  ASSIGN_OR_RETURN(ObjectId packed_id, Keep(*packed));
  return Make({.function = function, .parameters = "", .inputs = {packed_id}},
              bytes);
}

bool ObjectPlan::IsBetterThan(uint64_t bytes) const {
  if (stored_bytes_ < bytes) return true;
  return !sharable_.empty() && stored_bytes_ - bytes <= bytes / 1000;
}

void ObjectPlan::Add(ObjectPlan other) {
  sharable_.insert(other.sharable_.begin(), other.sharable_.end());
  for (const auto &[id, bytes] : other.kept_) {
    if (!made_ids_.contains(id) && kept_.emplace(id, bytes).second) {
      stored_bytes_ += bytes->size();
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

std::vector<ObjectPlan::Part> ObjectPlan::Parts() const {
  std::vector<Part> parts;
  for (const auto &[id, bytes] : kept_) {
    parts.push_back({.id = id,
                     .is_made = false,
                     .size = bytes->size(),
                     .stored_bytes = bytes->size() + TreeBytes(bytes->size()),
                     .inputs = {}});
  }
  for (const Made &made : made_) {
    const Recipe &recipe = made.conversion.recipe;

    parts.push_back(
        {.id = recipe.object,
         .is_made = true,
         .is_made_deep = made.making.function->is_deep(),
         .size = recipe.size,
         .stored_bytes = EncodeRecipe(recipe).size() + TreeBytes(recipe.size),
         .inputs = recipe.inputs});
  }
  return parts;
}

absl::Status ObjectPlan::Try() const {
  absl::flat_hash_map<ObjectId, const Bytes *absl_nonnull> objects = kept_;
  OpenedObjects opened;
  std::vector<uint8_t> room(size_t{1} << 21);
  for (const Made &made : made_) {
    std::vector<const Bytes *absl_nonnull> inputs;
    for (const ObjectId &id : made.making.inputs) {
      auto input = objects.find(id);
      if (input == objects.end()) {
        return absl::InvalidArgumentError("A plan needs an unknown object");
      }
      inputs.push_back(input->second);
    }
    ASSIGN_OR_RETURN(
        std::unique_ptr<const Bytes> made_again,
        made.making.function->Open(made.making.parameters, inputs));
    const Bytes &rebuilt = opened.Add(std::move(made_again));
    Comparison comparison = Compare(*made.conversion.original, rebuilt, room);
    if (!comparison.same.has_value()) {
      RETURN_IF_ERROR(comparison.original);
      return comparison.rebuilt;
    }
    objects[made.conversion.recipe.object] = &rebuilt;
  }
  return absl::OkStatus();
}

absl::StatusOr<absl::flat_hash_set<ObjectId>> ObjectPlan::MadeFromPlanned(
    absl::FunctionRef<absl::StatusOr<std::vector<ObjectId>>(const ObjectId &)>
        inputs_of) const {
  absl::flat_hash_set<ObjectId> found;
  // Whether each object is one that the plan makes, or is made from one.
  absl::flat_hash_map<ObjectId, bool> leads;
  for (const auto &[kept, bytes] : kept_) {
    // The second time that an object comes up, all under it is in `leads`.
    std::vector<std::pair<ObjectId, bool>> next = {{kept, false}};
    while (!next.empty()) {
      auto [id, is_done] = next.back();
      next.pop_back();
      if (!is_done && !leads.emplace(id, made_ids_.contains(id)).second) {
        continue;
      }
      if (leads[id]) continue;
      ASSIGN_OR_RETURN(std::vector<ObjectId> inputs, inputs_of(id));
      if (is_done) {
        leads[id] = absl::c_any_of(
            inputs, [&](const ObjectId &input) { return leads.at(input); });
        continue;
      }
      if (inputs.empty()) continue;
      next.emplace_back(id, true);
      for (const ObjectId &input : inputs) next.emplace_back(input, false);
    }
    if (leads[kept]) found.insert(kept);
  }
  return found;
}

absl::Status ObjectPlan::Commit(Store &store) const {
  for (const auto &[id, bytes] : kept_) {
    ASSIGN_OR_RETURN(ObjectId stored, store.Put(*bytes));
    if (stored != id) {
      return absl::AbortedError("a file changed as it was read");
    }
  }
  ASSIGN_OR_RETURN(
      absl::flat_hash_set<ObjectId> circular,
      MadeFromPlanned(
          [&](const ObjectId &id) -> absl::StatusOr<std::vector<ObjectId>> {
            ASSIGN_OR_RETURN(std::optional<Recipe> recipe,
                             store.FindRecipe(id));
            return recipe.has_value() ? std::move(recipe->inputs)
                                      : std::vector<ObjectId>();
          }));
  // A plan that is wrong is to cost no recipe.
  if (!circular.empty()) RETURN_IF_ERROR(Try());
  for (const ObjectId &id : circular) {
    RETURN_IF_ERROR(store.KeepOnlyBytes(id));
  }
  std::vector<Conversion> conversions;
  for (const Made &made : made_) {
    conversions.push_back(made.conversion);
  }
  return store.Commit(conversions);
}

absl::Status ObjectPlan::CommitOr(const ObjectPlan &instead, Store &store,
                                  absl::Status &fault) const {
  absl::Status status = Commit(store);
  // Without the store, a plan that is right comes out right.
  if (status.ok() || Try().ok()) return status;
  fault = absl::DataLossError(absl::StrCat(
      "It is stored as it is, since refold could not make it again from what "
      "it packed. That is a fault in refold, please report it: ",
      status.ToString()));
  return instead.Commit(store);
}

}  // namespace refold
