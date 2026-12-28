// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/object_plan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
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
#include "refold/read_time.h"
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
    std::string_view way, const ObjectId &id, const Bytes &bytes,
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
  PackedObjects *before = scratch_->packed();
  if (before != nullptr) {
    const Bytes *known = before->Find(way, id);
    if (known != nullptr) return known;
  }
  ASSIGN_OR_RETURN(const Bytes *packed, scratch_->MakeFile(write));
  if (before != nullptr) {
    before->Note(way, id, bytes.size(), *packed);
  }
  return packed;
}

absl::StatusOr<ObjectId> ObjectPlan::Pack(const Bytes &bytes,
                                          std::span<const uint64_t> groups) {
  return PackAs(scratch_->unxz()->name(), bytes, groups);
}

absl::StatusOr<ObjectId> ObjectPlan::PackAs(std::string_view way,
                                            const Bytes &bytes,
                                            std::span<const uint64_t> groups) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(bytes));
  if (Has(id)) return id;
  const Function *function = scratch_->unxz();
  ASSIGN_OR_RETURN(
      const Bytes *packed,
      PackFor(way, id, bytes, [&](const bedrock::FileDescriptor &out) {
        return WriteXzBlocks(scratch_->computing(), bytes, groups, out)
            .status();
      }));
  if (scratch_->mode() == Mode::kDeep) {
    ASSIGN_OR_RETURN(const Bytes *general,
                     PackFor(scratch_->general()->name(), id, bytes,
                             [&](const bedrock::FileDescriptor &out) {
                               return WriteGeneralPack(scratch_->computing(),
                                                       bytes, {}, out)
                                   .status();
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

absl::StatusOr<ObjectPlan> ObjectPlan::Without(
    std::span<const ObjectId> roots,
    const absl::flat_hash_set<ObjectId> &packed) const {
  // Each is made after what it is made from.
  absl::flat_hash_set<ObjectId> needed(roots.begin(), roots.end());
  for (const Made &made : std::views::reverse(made_)) {
    const ObjectId &id = made.conversion.recipe.object;
    if (!needed.contains(id) || packed.contains(id)) continue;
    needed.insert(made.making.inputs.begin(), made.making.inputs.end());
  }
  ObjectPlan plan(*scratch_);
  // What stays is not hashed again.
  for (const auto &[id, bytes] : kept_) {
    if (!needed.contains(id)) continue;
    plan.kept_.emplace(id, bytes);
    plan.stored_bytes_ += bytes->size();
  }
  std::string_view unxz = scratch_->unxz()->name();
  for (const Made &made : made_) {
    const ObjectId &id = made.conversion.recipe.object;
    const Bytes *original = made.conversion.original;
    if (original == nullptr) return absl::InternalError("A plan has originals");
    if (!needed.contains(id)) continue;
    if (!packed.contains(id)) {
      if (plan.Has(id)) continue;
      plan.stored_bytes_ += EncodeRecipe(made.conversion.recipe).size();
      plan.made_ids_.insert(id);
      plan.made_.push_back(made);
      continue;
    }
    // Several short blocks are made at the same time, and a read needs less of
    // each than of a long one.
    constexpr uint64_t kShort = uint64_t{8} << 20;
    uint64_t size = original->size();
    bool is_short = short_.contains(id) ||
                    (made.making.function->name() == unxz && size <= kShort);
    if (is_short) {
      RETURN_IF_ERROR(plan.Keep(*original).status());
      continue;
    }
    std::vector<uint64_t> groups(static_cast<size_t>(size / kShort), kShort);
    if (size % kShort != 0) groups.push_back(size % kShort);
    RETURN_IF_ERROR(
        plan.PackAs("unxz in short blocks", *original, groups).status());
    plan.short_.insert(id);
  }
  for (const ObjectId &id : sharable_) {
    if (plan.Has(id)) plan.NoteSharable(id);
  }
  plan.short_.insert(short_.begin(), short_.end());
  return plan;
}

absl::StatusOr<ObjectPlan> ObjectPlan::WithinLimits(
    std::span<const ObjectId> roots, const ReadLimits &limits) const {
  if (scratch_->mode() == Mode::kDeep) return *this;
  ObjectPlan plan = *this;
  // Each time, something is packed in short blocks, once at most, or kept.
  while (true) {
    absl::flat_hash_map<ObjectId, const Made *> made;
    for (const Made &one : plan.made_) {
      made.emplace(one.conversion.recipe.object, &one);
    }
    auto find = [&](const ObjectId &id) -> absl::StatusOr<HowMade> {
      auto one = made.find(id);
      if (one != made.end()) {
        const Making &making = one->second->making;
        const Bytes *original = one->second->conversion.original;
        if (original == nullptr) {
          return absl::InternalError("A plan has originals");
        }
        return HowMade{.function = making.function,
                       .parameters = making.parameters,
                       .inputs = making.inputs,
                       .bytes = original};
      }
      auto kept = plan.kept_.find(id);
      if (kept == plan.kept_.end()) {
        return absl::InvalidArgumentError("A plan needs an unknown object");
      }
      return HowMade{.parameters = {}, .inputs = {}, .bytes = kept->second};
    };
    absl::flat_hash_set<ObjectId> too_slow;
    {
      ReadTimes times(find, limits);
      for (const ObjectId &root : roots) {
        ASSIGN_OR_RETURN(absl::flat_hash_set<ObjectId> of_root,
                         times.TooSlow(root));
        too_slow.insert(of_root.begin(), of_root.end());
      }
    }
    if (too_slow.empty()) return plan;
    ASSIGN_OR_RETURN(plan, plan.Without(roots, too_slow));
    plan.is_held_back_ = true;
  }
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
