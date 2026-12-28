// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/upgrade.h"

#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/container_plan.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/deflate_pack.h"
#include "refold/gcz.h"
#include "refold/object_plan.h"
#include "refold/rar3_pack.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {
namespace {

// What the store notes in place of the candidate's name if these limits kept
// something out of its form.
std::string NameWithin(const Candidate &candidate, const ReadLimits &limits) {
  return absl::StrCat(candidate.name, " within ", ReadLimitsText(limits));
}
// Whether the store noted so that the candidate needs no other try.
bool IsAmong(const std::map<std::string, uint32_t> &tried,
             const Candidate &candidate, const ReadLimits &limits) {
  return absl::c_any_of(
      std::array{candidate.name, NameWithin(candidate, limits)},
      [&](const std::string &name) {
        auto number = tried.find(name);
        return number != tried.end() && number->second >= candidate.number;
      });
}

// What the store has for one object, without what it is made from.
struct Form {
  uint64_t bytes = 0;
  // Of these, those that stay with any other recipe.
  uint64_t restored = 0;
  // Of the object itself.
  uint64_t size = 0;
  // Whether it can be read from its bytes, or from a file outside.
  bool is_there = false;
  // Whether a function of the deep archive makes it.
  bool is_made_deep = false;
  // Whether a function packs it from its inputs.
  bool is_packed = false;
  // Whether its bytes are counted beside a recipe, by a plan. They stay with
  // that one alone.
  bool has_kept_bytes = false;
  std::vector<ObjectId> inputs;
};

// How many bytes all that is needed takes, and how that changes with a plan.
class Usage {
 public:
  static absl::StatusOr<Usage> Of(const Store &store,
                                  std::span<const ObjectId> asked_for) {
    Usage usage(store);
    for (const ObjectId &id : asked_for) RETURN_IF_ERROR(usage.Use(id));
    return usage;
  }

  bool IsNeeded(const ObjectId &id) const {
    auto found = users_.find(id);
    return found != users_.end() && found->second != 0;
  }
  uint64_t bytes() const { return bytes_; }

  // Those that a function of the deep archive makes: the object itself, or else
  // the first ones on each way down from it.
  absl::StatusOr<std::vector<ObjectId>> MadeDeepBelow(const ObjectId &first) {
    std::vector<ObjectId> found;
    if (!has_deep_) return found;
    absl::flat_hash_set<ObjectId> seen;
    std::vector<ObjectId> next = {first};
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (!seen.insert(id).second) continue;
      ASSIGN_OR_RETURN(const Form *form, FormOf(id));
      if (form->is_made_deep) {
        found.push_back(id);
      } else {
        next.insert(next.end(), form->inputs.begin(), form->inputs.end());
      }
    }
    return found;
  }
  // As Store::IsDeep.
  absl::StatusOr<bool> IsDeep(const ObjectId &first) {
    if (!has_deep_) return false;
    absl::flat_hash_set<ObjectId> seen;
    std::vector<ObjectId> next = {first};
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (!seen.insert(id).second) continue;
      ASSIGN_OR_RETURN(const Form *form, FormOf(id));
      if (form->is_there) continue;
      if (form->is_made_deep) return true;
      next.insert(next.end(), form->inputs.begin(), form->inputs.end());
    }
    return false;
  }

  // What is needed and is more than a file outside, each before what it is made
  // from.
  std::vector<ObjectId> InOrder(std::span<const ObjectId> asked_for) const {
    std::vector<ObjectId> order;
    absl::flat_hash_set<ObjectId> seen;
    // The second time that an object comes up, all under it is in `order`.
    std::vector<std::pair<ObjectId, bool>> next;
    for (const ObjectId &first : asked_for) next.emplace_back(first, false);
    while (!next.empty()) {
      auto [id, is_done] = next.back();
      next.pop_back();
      const Form &form = forms_.at(id);
      if (is_done) {
        if (form.bytes != 0) order.push_back(id);
      } else if (seen.insert(id).second) {
        next.emplace_back(id, true);
        for (const ObjectId &input : form.inputs)
          next.emplace_back(input, false);
      }
    }
    absl::c_reverse(order);
    return order;
  }

  // Those from which a function packs what is above them.
  absl::flat_hash_set<ObjectId> BelowPackers() const {
    std::vector<ObjectId> next;
    for (const auto &[id, form] : forms_) {
      if (form.is_packed) absl::c_copy(form.inputs, std::back_inserter(next));
    }
    absl::flat_hash_set<ObjectId> below;
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (!below.insert(id).second) continue;
      auto form = forms_.find(id);
      if (form == forms_.end()) continue;
      absl::c_copy(form->second.inputs, std::back_inserter(next));
    }
    return below;
  }

  // What Undo needs.
  using Before = std::vector<std::pair<ObjectId, Form>>;
  // Whether it would be deep without its own bytes.
  absl::StatusOr<bool> IsDeepByRecipe(const ObjectId &id) {
    ASSIGN_OR_RETURN(const Form *form, FormOf(id));
    if (form->is_made_deep) return true;
    const std::vector<ObjectId> kInputs = form->inputs;
    for (const ObjectId &input : kInputs) {
      ASSIGN_OR_RETURN(bool is_deep, IsDeep(input));
      if (is_deep) return true;
    }
    return false;
  }
  // Whether bytes that no recipe replaces are counted for it.
  absl::StatusOr<bool> HasOwnBytes(const ObjectId &id) {
    ASSIGN_OR_RETURN(const Form *form, FormOf(id));
    return form->restored != 0;
  }
  absl::StatusOr<bool> IsMadeDeep(const ObjectId &id) {
    ASSIGN_OR_RETURN(const Form *form, FormOf(id));
    return form->is_made_deep;
  }

  // What the store does with some objects of a plan.
  struct Exceptions {
    // Their recipes are not taken.
    absl::flat_hash_set<ObjectId> refused;
    // Their bytes stay beside a recipe that needs no file outside.
    absl::flat_hash_set<ObjectId> kept;
  };
  // As if the plan were taken.
  absl::StatusOr<Before> Take(const ObjectPlan &plan,
                              const Exceptions &exceptions) {
    ASSIGN_OR_RETURN(
        absl::flat_hash_set<ObjectId> circular,
        plan.MadeFromPlanned(
            [&](const ObjectId &id) -> absl::StatusOr<std::vector<ObjectId>> {
              ASSIGN_OR_RETURN(const Form *form, FormOf(id));
              return form->inputs;
            }));
    Before before;
    std::vector<std::pair<ObjectId, Form>> changed;
    for (ObjectPlan::Part &part : plan.Parts()) {
      if (exceptions.refused.contains(part.id)) continue;
      // The store writes it into each recipe.
      if (part.is_made) part.stored_bytes += store_->version().size();
      Form form = {.bytes = part.stored_bytes,
                   .restored = 0,
                   .size = part.size,
                   .is_there = true,
                   .is_made_deep = part.is_made_deep,
                   .inputs = std::move(part.inputs)};
      has_deep_ = has_deep_ || part.is_made_deep;
      ASSIGN_OR_RETURN(const Form *known, FormOf(part.id));
      if (part.is_made) {
        form.bytes += known->restored;
        form.restored = known->restored;
        form.is_there = known->is_there;
      } else if (!circular.contains(part.id)) {
        if (known->bytes != 0 && known->inputs.empty()) continue;
        // Its bytes are stored beside its recipe. They stay if that needs a
        // file outside the store, or is too slow.
        Form kept = *known;
        if (kept.has_kept_bytes) continue;
        if (kept.bytes != 0 && !exceptions.kept.contains(part.id)) {
          ASSIGN_OR_RETURN(bool needs_files, NeedsFiles(part.id));
          if (!needs_files) continue;
        }
        form.bytes += kept.bytes;
        form.restored = kept.restored;
        form.inputs = std::move(kept.inputs);
        form.is_made_deep = kept.is_made_deep;
        form.has_kept_bytes = kept.bytes != 0;
      }
      if (IsNeeded(part.id)) {
        changed.emplace_back(part.id, std::move(form));
      } else {
        before.emplace_back(part.id,
                            std::exchange(forms_[part.id], std::move(form)));
      }
    }
    for (auto &[id, form] : changed) {
      // One before it may have made it needless.
      ASSIGN_OR_RETURN(
          Form old, IsNeeded(id) ? Change(id, std::move(form))
                                 : std::exchange(forms_[id], std::move(form)));
      before.emplace_back(id, std::move(old));
    }
    return before;
  }
  // As if these had their bytes, and no recipes.
  absl::StatusOr<Before> TakeBytes(std::span<const ObjectId> ids) {
    Before before;
    for (const ObjectId &id : ids) {
      ASSIGN_OR_RETURN(const Form *known, FormOf(id));
      Form form = {.bytes = known->size + TreeBytes(known->size),
                   .restored = 0,
                   .size = known->size,
                   .is_there = true,
                   .is_made_deep = false,
                   .inputs = {}};
      ASSIGN_OR_RETURN(
          Form old, IsNeeded(id) ? Change(id, std::move(form))
                                 : std::exchange(forms_[id], std::move(form)));
      before.emplace_back(id, std::move(old));
    }
    return before;
  }
  absl::Status Undo(Before before) {
    for (; !before.empty(); before.pop_back()) {
      auto &[id, form] = before.back();
      if (IsNeeded(id)) {
        RETURN_IF_ERROR(Change(id, std::move(form)).status());
      } else {
        forms_[id] = std::move(form);
      }
    }
    return absl::OkStatus();
  }

 private:
  explicit Usage(const Store &store) : store_(&store) {}

  // Whether it cannot be made without a file outside.
  absl::StatusOr<bool> NeedsFiles(const ObjectId &first) {
    absl::flat_hash_set<ObjectId> seen;
    std::vector<ObjectId> next = {first};
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (!seen.insert(id).second) continue;
      ASSIGN_OR_RETURN(const Form *form, FormOf(id));
      if (form->bytes == 0) return true;
      if (form->restored != 0) continue;
      next.insert(next.end(), form->inputs.begin(), form->inputs.end());
    }
    return false;
  }

  absl::StatusOr<const Form *> FormOf(const ObjectId &id) {
    auto known = forms_.find(id);
    if (known != forms_.end()) return &known->second;
    Form form;
    ASSIGN_OR_RETURN(form.bytes, store_->BytesFor(id));
    ASSIGN_OR_RETURN(form.restored, store_->RestoredBytes(id));
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store_->FindRecipe(id));
    ASSIGN_OR_RETURN(form.is_there, store_->IsStored(id));
    if (!form.is_there) {
      ASSIGN_OR_RETURN(std::optional<Place> place, store_->FindGoodPlace(id));
      form.is_there = place.has_value();
    }
    if (recipe.has_value()) {
      form.size = recipe->size;
      form.inputs = std::move(recipe->inputs);
      form.is_packed = recipe->function == DeflatePackFunction()->name() ||
                       recipe->function == Rar4PackFunction()->name() ||
                       recipe->function == GczFunction()->name();
      ASSIGN_OR_RETURN(form.is_made_deep, store_->IsMadeDeep(id));
      has_deep_ = has_deep_ || form.is_made_deep;
    }
    return &forms_.emplace(id, std::move(form)).first->second;
  }

  // Of a needed object. Returns the old form.
  absl::StatusOr<Form> Change(const ObjectId &id, Form form) {
    // First what the new one needs, so that what both need stays.
    for (const ObjectId &input : form.inputs) RETURN_IF_ERROR(Use(input));
    bytes_ += form.bytes;
    Form old = std::exchange(forms_[id], std::move(form));
    bytes_ -= old.bytes;
    for (const ObjectId &input : old.inputs) Leave(input);
    return old;
  }

  absl::Status Use(const ObjectId &first) {
    std::vector<ObjectId> next = {first};
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (++users_[id] != 1) continue;
      ASSIGN_OR_RETURN(const Form *form, FormOf(id));
      bytes_ += form->bytes;
      next.insert(next.end(), form->inputs.begin(), form->inputs.end());
    }
    return absl::OkStatus();
  }
  void Leave(const ObjectId &first) {
    std::vector<ObjectId> next = {first};
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (--users_[id] != 0) continue;
      const Form &form = forms_[id];
      bytes_ -= form.bytes;
      next.insert(next.end(), form.inputs.begin(), form.inputs.end());
    }
  }

  const Store *store_;
  absl::flat_hash_map<ObjectId, Form> forms_;
  // How many times an object is asked for, or is an input of a needed one.
  absl::flat_hash_map<ObjectId, uint64_t> users_;
  uint64_t bytes_ = 0;
  // Whether any form is so.
  bool has_deep_ = false;
};

// What of an object a normal root needs, and a function of the deep archive
// makes.
absl::StatusOr<std::vector<ObjectId>> TooDeep(Usage &usage, const Usage &normal,
                                              const ObjectId &id) {
  if (!normal.IsNeeded(id)) return std::vector<ObjectId>();
  return usage.MadeDeepBelow(id);
}

class Upgrader {
 public:
  // What a better form must save for each object of its plan: more than the
  // notes of what was tried on them, and than the name of a longer version of
  // refold in their recipes.
  static constexpr uint64_t kLeastSaved = 256;

  Upgrader(Store &store, const std::vector<Candidate> &candidates,
           const UpgradeOptions &options, Usage usage, Usage normal,
           std::vector<ObjectId> asked_for_normal)
      : store_(store),
        candidates_(candidates),
        options_(options),
        usage_(std::move(usage)),
        below_packers_(usage_.BelowPackers()),
        normal_(std::move(normal)),
        asked_for_normal_(std::move(asked_for_normal)) {}

  bool IsNeeded(const ObjectId &id) const { return usage_.IsNeeded(id); }
  absl::StatusOr<bool> IsTooDeep(const ObjectId &id) {
    ASSIGN_OR_RETURN(std::vector<ObjectId> too_deep,
                     TooDeep(usage_, normal_, id));
    return !too_deep.empty();
  }
  absl::StatusOr<bool> IsUntried(const ObjectId &id) {
    ASSIGN_OR_RETURN(bool is_too_deep, IsTooDeep(id));
    if (is_too_deep) return true;
    for (const Candidate &candidate : candidates_) {
      if (!IsFor(candidate, id)) continue;
      ASSIGN_OR_RETURN(bool was_tried, WasTried(id, candidate));
      if (!was_tried) return true;
    }
    return false;
  }

  absl::StatusOr<Upgraded> Run(const ObjectId &id) {
    Upgraded result;
    result.id = id;
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, store_.Get(id));
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store_.FindRecipe(id));
    const bool kIsWhole = !recipe.has_value();
    ASSIGN_OR_RETURN(std::vector<ObjectId> too_deep,
                     TooDeep(usage_, normal_, id));
    const uint64_t kBefore = usage_.bytes();
    // It owns what the plan speaks of.
    std::unique_ptr<Scratch> best_scratch;
    std::optional<ObjectPlan> best;
    // With that one, or without a plan: what is too deep is then stored as it
    // is, or does better when its own turn comes.
    uint64_t least = kBefore;
    bool takes_bytes = false;
    // What is stored whatever becomes of this object, as others need it.
    std::vector<ObjectId> stored_anyway;
    if (!too_deep.empty()) {
      ASSIGN_OR_RETURN(least, BytesAfter(usage_.TakeBytes(too_deep)));
      ASSIGN_OR_RETURN(Weighed weighed, WeighTogether(id, too_deep));
      takes_bytes = weighed.takes_own_bytes;
      if (takes_bytes) {
        ASSIGN_OR_RETURN(least,
                         BytesAfter(usage_.TakeBytes(std::span(&id, 1))));
      } else if (weighed.is_shared) {
        stored_anyway = too_deep;
      }
    }
    const uint64_t kWithoutPlan = least;
    const bool kMustChange = !too_deep.empty() && stored_anyway.empty();
    // And whether the limits held the form back.
    std::vector<std::pair<const Candidate *, bool>> tried;
    const Candidate *best_candidate = nullptr;
    for (const Candidate &candidate : candidates_) {
      if (!IsFor(candidate, id)) continue;
      ASSIGN_OR_RETURN(bool was_tried, WasTried(id, candidate));
      if (was_tried && too_deep.empty()) continue;
      ASSIGN_OR_RETURN(
          std::unique_ptr<Scratch> scratch,
          Scratch::Make(options_.scratch, MostUnpacked(bytes->size())));
      std::optional<Scratch::PackedAbove> above;
      if (below_packers_.contains(id)) above.emplace(*scratch);
      ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                       candidate.plan(*bytes, *scratch));
      tried.emplace_back(&candidate, false);
      if (!plan.has_value()) continue;
      if (!plan->Has(id)) {
        return absl::InternalError(
            absl::StrCat(candidate.name, " made a plan of another object"));
      }
      ASSIGN_OR_RETURN(plan,
                       plan->WithinLimits(std::span(&id, 1), options_.limits));
      tried.back().second = plan->IsHeldBack();
      // Whether it is best stored as it is was weighed above.
      if (!too_deep.empty() && !plan->Makes(id)) continue;
      ASSIGN_OR_RETURN(Usage::Before before, usage_.TakeBytes(stored_anyway));
      absl::StatusOr<uint64_t> with_plan = BytesWith(*plan, id);
      // Whatever came of it: the other objects still have their turns.
      RETURN_IF_ERROR(usage_.Undo(std::move(before)));
      ASSIGN_OR_RETURN(uint64_t after, std::move(with_plan));
      bool is_smaller =
          after < least &&
          (kMustChange ||
           kWithoutPlan >= after + kLeastSaved * plan->Parts().size());
      bool is_for_others = kIsWhole && !best.has_value() &&
                           plan->HasSharableBesides(id) &&
                           after <= kBefore + bytes->size() / 1000;
      if (!is_smaller && !is_for_others) continue;
      least = after;
      best = std::move(plan);
      best_scratch = std::move(scratch);
      best_candidate = &candidate;
    }
    if (best.has_value()) {
      ASSIGN_OR_RETURN(Usage::Exceptions exceptions, ExceptionsOf(*best, id));
      RETURN_IF_ERROR(ForgetWhatLeaves(*best, exceptions, !too_deep.empty()));
      RETURN_IF_ERROR(options_.apply ? best->Commit(store_) : best->Try());
      if (options_.apply) RETURN_IF_ERROR(CheckTaken(*best, id));
      result.candidate = best_candidate->name;
      RETURN_IF_ERROR(usage_.Take(*best, exceptions).status());
      RETURN_IF_ERROR(normal_.Take(*best, exceptions).status());
    } else if (takes_bytes) {
      if (options_.apply) {
        RETURN_IF_ERROR(ForgetDeep(id));
        ASSIGN_OR_RETURN(ObjectId stored, store_.Put(*bytes));
        RETURN_IF_ERROR(store_.KeepOnlyBytes(stored));
      }
      RETURN_IF_ERROR(usage_.TakeBytes(std::span(&id, 1)).status());
      RETURN_IF_ERROR(normal_.TakeBytes(std::span(&id, 1)).status());
    }
    const uint64_t kAfter = usage_.bytes();
    if (kAfter < kBefore) result.saved = kBefore - kAfter;
    if (kAfter > kBefore) result.added = kAfter - kBefore;
    // Only now: if it is stopped before, it is tried again.
    for (const auto &[candidate, is_held_back] : tried) {
      Note(id, *candidate, is_held_back, result);
    }
    if (best.has_value()) {
      // A plan that was not taken may have had better forms of its parts, so
      // only of this one they need not be tried.
      for (const ObjectPlan::Part &part : best->Parts()) {
        if (part.id != id && usage_.IsNeeded(part.id)) {
          Note(part.id, *best_candidate, best->IsHeldBack(), result);
        }
      }
    }
    return result;
  }

 private:
  // Of an object that is too deep by these.
  struct Weighed {
    // Whether to store its own bytes, and not theirs.
    bool takes_own_bytes = false;
    // Whether normal roots need more that is made from them.
    bool is_shared = false;
  };
  // If its own bytes are stored, they need not leave the deep archive, but all
  // that normal roots need of them has to be stored so. That is why it is
  // weighed together.
  absl::StatusOr<Weighed> WeighTogether(const ObjectId &id,
                                        const std::vector<ObjectId> &too_deep) {
    if (absl::c_linear_search(too_deep, id)) {
      return Weighed{.takes_own_bytes = true, .is_shared = false};
    }
    auto [known, is_new] = weighed_.try_emplace(too_deep);
    if (!is_new) return known->second;
    const absl::flat_hash_set<ObjectId> kTooDeep(too_deep.begin(),
                                                 too_deep.end());
    std::vector<ObjectId> all = {id};
    for (const ObjectId &one : asked_for_normal_) {
      if (one == id) continue;
      ASSIGN_OR_RETURN(std::vector<ObjectId> below, usage_.MadeDeepBelow(one));
      if (absl::c_any_of(below, [&](const ObjectId &deep) {
            return kTooDeep.contains(deep);
          })) {
        all.push_back(one);
      }
    }
    ASSIGN_OR_RETURN(uint64_t with_own, BytesAfter(usage_.TakeBytes(all)));
    ASSIGN_OR_RETURN(uint64_t with_theirs,
                     BytesAfter(usage_.TakeBytes(too_deep)));
    known->second = {.takes_own_bytes = with_own <= with_theirs,
                     .is_shared = all.size() > 1};
    return known->second;
  }
  bool IsFor(const Candidate &candidate, const ObjectId &id) const {
    return candidate.mode == Mode::kNormal || !normal_.IsNeeded(id);
  }
  // For a plan of this object. The store does not take a recipe that would make
  // something deep that a normal root needs, and Free leaves such an object its
  // bytes.
  absl::StatusOr<Usage::Exceptions> ExceptionsOf(const ObjectPlan &plan,
                                                 const ObjectId &id) {
    Usage::Exceptions exceptions;
    // Whether each object of the plan is deep then.
    absl::flat_hash_map<ObjectId, bool> deep;
    for (const ObjectPlan::Part &part : plan.Parts()) {
      if (!part.is_made) {
        deep[part.id] = false;
        if (!normal_.IsNeeded(id) && !normal_.IsNeeded(part.id)) continue;
        ASSIGN_OR_RETURN(bool is_slow, usage_.IsDeepByRecipe(part.id));
        ASSIGN_OR_RETURN(bool has_bytes, usage_.HasOwnBytes(part.id));
        if (is_slow && !has_bytes) exceptions.kept.insert(part.id);
        continue;
      }
      ASSIGN_OR_RETURN(bool was_deep, usage_.IsDeep(part.id));
      bool is_deep = part.is_made_deep;
      for (const ObjectId &input : part.inputs) {
        auto planned = deep.find(input);
        is_deep = is_deep || (planned != deep.end() && planned->second);
      }
      if (is_deep && !was_deep && normal_.IsNeeded(part.id)) {
        exceptions.refused.insert(part.id);
        is_deep = false;
      }
      deep[part.id] = is_deep;
    }
    return exceptions;
  }
  absl::StatusOr<uint64_t> BytesWith(const ObjectPlan &plan,
                                     const ObjectId &id) {
    ASSIGN_OR_RETURN(Usage::Exceptions exceptions, ExceptionsOf(plan, id));
    return BytesAfter(usage_.Take(plan, exceptions));
  }
  // Has what leaves the deep archive by this plan tried again when it is back.
  absl::Status ForgetWhatLeaves(const ObjectPlan &plan,
                                const Usage::Exceptions &exceptions,
                                bool was_too_deep) {
    std::vector<ObjectId> leaving;
    for (const ObjectPlan::Part &part : plan.Parts()) {
      ASSIGN_OR_RETURN(bool was_made_deep, usage_.IsMadeDeep(part.id));
      if (was_too_deep || was_made_deep) leaving.push_back(part.id);
    }
    if (leaving.empty()) return absl::OkStatus();
    ASSIGN_OR_RETURN(Usage::Before before, usage_.Take(plan, exceptions));
    absl::flat_hash_set<ObjectId> still_deep;
    for (const ObjectId &id : leaving) {
      ASSIGN_OR_RETURN(bool is_made_deep, usage_.IsMadeDeep(id));
      if (is_made_deep) still_deep.insert(id);
    }
    RETURN_IF_ERROR(usage_.Undo(std::move(before)));
    for (const ObjectId &id : leaving) {
      if (!still_deep.contains(id)) RETURN_IF_ERROR(ForgetDeep(id));
    }
    return absl::OkStatus();
  }
  // That the store has the object by the recipe of the plan.
  absl::Status CheckTaken(const ObjectPlan &plan, const ObjectId &id) const {
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store_.FindRecipe(id));
    for (const ObjectPlan::Part &part : plan.Parts()) {
      if (part.id != id || !part.is_made) continue;
      if (recipe.has_value() && recipe->inputs == part.inputs) continue;
      return absl::InternalError(
          absl::StrCat("The store did not take the new form of ", id.Hex()));
    }
    return absl::OkStatus();
  }
  // Has what is about to leave the deep archive tried again when it comes back.
  // Before it leaves, so that a run that is stopped forgets too much at most.
  absl::Status ForgetDeep(const ObjectId &id) {
    for (const Candidate &candidate : candidates_) {
      if (candidate.mode != Mode::kDeep) continue;
      ASSIGN_OR_RETURN(bool was_tried, WasTried(id, candidate));
      if (!was_tried) continue;
      tried_[id][candidate.name] = 0;
      if (options_.apply) {
        RETURN_IF_ERROR(store_.NoteTried(id, candidate.name, 0));
      }
    }
    return absl::OkStatus();
  }
  // How many bytes all that is needed takes with these changes, which are then
  // undone.
  absl::StatusOr<uint64_t> BytesAfter(absl::StatusOr<Usage::Before> changes) {
    RETURN_IF_ERROR(changes.status());
    uint64_t bytes = usage_.bytes();
    RETURN_IF_ERROR(usage_.Undo(*std::move(changes)));
    return bytes;
  }
  void Note(const ObjectId &id, const Candidate &candidate, bool is_held_back,
            Upgraded &result) {
    std::string name =
        is_held_back ? NameWithin(candidate, options_.limits) : candidate.name;
    tried_[id][name] = candidate.number;
    if (options_.apply) {
      result.noted.Update(store_.NoteTried(id, name, candidate.number));
    }
  }
  absl::StatusOr<bool> WasTried(const ObjectId &id,
                                const Candidate &candidate) {
    auto [tried, is_new] = tried_.try_emplace(id);
    if (is_new) {
      ASSIGN_OR_RETURN(Tried noted, store_.FindTried(id));
      tried->second = std::move(noted.candidates);
    }
    return IsAmong(tried->second, candidate, options_.limits);
  }

  Store &store_;
  const std::vector<Candidate> &candidates_;
  const UpgradeOptions &options_;
  Usage usage_;
  // As the store had them at first: each is looked at before what is below it.
  absl::flat_hash_set<ObjectId> below_packers_;
  // The same as `usage_`, of what normal roots need alone.
  Usage normal_;
  // The normal roots, and the files of their manifests.
  std::vector<ObjectId> asked_for_normal_;
  // By what is too deep. It holds for the whole run, or the first objects would
  // be stored, and what they are made from too.
  absl::flat_hash_map<std::vector<ObjectId>, Weighed> weighed_;
  // As in the store, and with what was tried since.
  absl::flat_hash_map<ObjectId, std::map<std::string, uint32_t>> tried_;
};

absl::StatusOr<std::optional<ObjectPlan>> PlanAsContents(const Bytes &bytes,
                                                         Scratch &scratch) {
  ObjectPlan plan(scratch);
  Content content = {.name = "", .bytes = &bytes};
  ContainerFacts facts;
  RETURN_IF_ERROR(PlanContents(plan, std::span(&content, 1),
                               [&](std::span<const Content> inner) {
                                 return PlanContainer(inner[0], Mode::kNormal,
                                                      scratch, facts);
                               })
                      .status());
  return plan;
}

struct Needs {
  Usage usage;
  // What is to be tried, each before what it is made from.
  std::vector<ObjectId> order;
  // Of what normal roots need alone.
  Usage normal;
  // Those roots, and the files of their manifests.
  std::vector<ObjectId> asked_for_normal;
};
absl::StatusOr<Needs> NeedsOf(const Store &store,
                              const UpgradeOptions &options) {
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for, store.AskedFor());
  ASSIGN_OR_RETURN(Usage usage, Usage::Of(store, asked_for));
  if (!options.roots.empty()) {
    asked_for.clear();
    for (const ObjectId &root : options.roots) {
      ASSIGN_OR_RETURN(std::vector<ObjectId> of_root, store.AskedForBy(root));
      absl::c_copy(of_root, std::back_inserter(asked_for));
    }
  }
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for_normal,
                   store.AskedForNormal(options.modes));
  ASSIGN_OR_RETURN(Usage normal, Usage::Of(store, asked_for_normal));
  std::vector<ObjectId> order = usage.InOrder(asked_for);
  return Needs{.usage = std::move(usage),
               .order = std::move(order),
               .normal = std::move(normal),
               .asked_for_normal = std::move(asked_for_normal)};
}

}  // namespace

std::vector<Candidate> AllCandidates() {
  return {{.name = "contents", .number = 22, .plan = PlanAsContents}};
}

absl::StatusOr<std::vector<Untried>> FindUntried(
    const Store &store, const std::vector<Candidate> &candidates,
    const UpgradeOptions &options) {
  ASSIGN_OR_RETURN(Needs needs, NeedsOf(store, options));
  std::vector<Untried> untried;
  for (const ObjectId &id : needs.order) {
    bool is_normal = needs.normal.IsNeeded(id);
    ASSIGN_OR_RETURN(Tried tried, store.FindTried(id));
    ASSIGN_OR_RETURN(std::vector<ObjectId> too_deep,
                     TooDeep(needs.usage, needs.normal, id));
    if (too_deep.empty() &&
        absl::c_all_of(candidates, [&](const Candidate &candidate) {
          if (is_normal && candidate.mode == Mode::kDeep) return true;
          return IsAmong(tried.candidates, candidate, options.limits);
        })) {
      continue;
    }
    ASSIGN_OR_RETURN(uint64_t bytes, store.BytesFor(id));
    untried.push_back({.id = id, .bytes = bytes});
  }
  return untried;
}

absl::Status Upgrade(
    Store &store, const std::vector<Candidate> &candidates,
    const UpgradeOptions &options,
    absl::FunctionRef<absl::Status(const ObjectId &id,
                                   const absl::StatusOr<Upgraded> &result)>
        report) {
  ASSIGN_OR_RETURN(Needs needs, NeedsOf(store, options));
  Upgrader upgrader(store, candidates, options, std::move(needs.usage),
                    std::move(needs.normal), std::move(needs.asked_for_normal));
  absl::flat_hash_set<ObjectId> failed;
  auto run = [&](const ObjectId &id) {
    absl::StatusOr<Upgraded> result = upgrader.Run(id);
    bool has_failed = !result.ok();
    if (has_failed) failed.insert(id);
    return report(id, result);
  };
  for (const ObjectId &id : needs.order) {
    if (!upgrader.IsNeeded(id)) continue;
    ASSIGN_OR_RETURN(bool is_untried, upgrader.IsUntried(id));
    if (is_untried) RETURN_IF_ERROR(run(id));
  }
  // The new form of a normal root may be made from something that got deep
  // before it.
  for (const ObjectId &id : needs.order) {
    if (!upgrader.IsNeeded(id) || failed.contains(id)) continue;
    ASSIGN_OR_RETURN(bool is_too_deep, upgrader.IsTooDeep(id));
    if (is_too_deep) RETURN_IF_ERROR(run(id));
  }
  return absl::OkStatus();
}

}  // namespace refold
