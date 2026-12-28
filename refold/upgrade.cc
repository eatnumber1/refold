// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/upgrade.h"

#include <algorithm>
#include <cstdint>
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
#include "refold/core/note.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {
namespace {

// What the store has for one object, without what it is made from.
struct Form {
  uint64_t bytes = 0;
  // Of these, those that stay with any other recipe.
  uint64_t restored = 0;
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

  // What Undo needs.
  using Before = std::vector<std::pair<ObjectId, Form>>;
  // As if the plan were taken.
  absl::StatusOr<Before> Take(const ObjectPlan &plan) {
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
      // The store writes it into each recipe.
      if (part.is_made) part.stored_bytes += store_->version().size();
      Form form = {.bytes = part.stored_bytes,
                   .restored = 0,
                   .inputs = std::move(part.inputs)};
      ASSIGN_OR_RETURN(const Form *known, FormOf(part.id));
      if (part.is_made) {
        form.bytes += known->restored;
        form.restored = known->restored;
      } else if (!circular.contains(part.id)) {
        if (known->bytes != 0 && known->inputs.empty()) continue;
        // Its bytes are stored beside its recipe. They may stay, if that needs
        // a file outside the store.
        form.bytes += known->bytes;
        form.restored = known->restored;
        form.inputs = known->inputs;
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

  absl::StatusOr<const Form *> FormOf(const ObjectId &id) {
    auto known = forms_.find(id);
    if (known != forms_.end()) return &known->second;
    Form form;
    ASSIGN_OR_RETURN(form.bytes, store_->BytesFor(id));
    ASSIGN_OR_RETURN(form.restored, store_->RestoredBytes(id));
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store_->FindRecipe(id));
    if (recipe.has_value()) form.inputs = std::move(recipe->inputs);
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
};

class Upgrader {
 public:
  // What a better form must save for each object of its plan: more than the
  // notes of what was tried on them, and than the name of a longer version of
  // refold in their recipes.
  static constexpr uint64_t kLeastSaved = 256;

  Upgrader(Store &store, const std::vector<Candidate> &candidates,
           const UpgradeOptions &options, Usage usage)
      : store_(store),
        candidates_(candidates),
        options_(options),
        usage_(std::move(usage)) {}

  bool IsNeeded(const ObjectId &id) const { return usage_.IsNeeded(id); }
  absl::StatusOr<bool> IsUntried(const ObjectId &id) {
    for (const Candidate &candidate : candidates_) {
      ASSIGN_OR_RETURN(bool was_tried, WasTried(id, candidate));
      if (!was_tried) return true;
    }
    return false;
  }

  absl::StatusOr<Upgraded> Run(const ObjectId &id) {
    Upgraded result;
    result.id = id;
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes, store_.Get(id));
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store_.FindRecipe(id));
    bool is_whole = !recipe.has_value();
    std::optional<ObjectPlan> best;
    std::vector<const Candidate *> tried;
    const Candidate *best_candidate = nullptr;
    for (const Candidate &candidate : candidates_) {
      ASSIGN_OR_RETURN(bool was_tried, WasTried(id, candidate));
      if (was_tried) continue;
      ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                       PlanOf(candidate, bytes));
      tried.push_back(&candidate);
      if (!plan.has_value()) continue;
      if (!plan->Has(id)) {
        return absl::InternalError(
            absl::StrCat(candidate.name, " made a plan of another object"));
      }
      uint64_t before = usage_.bytes();
      ASSIGN_OR_RETURN(Usage::Before changes, usage_.Take(*plan));
      uint64_t after = usage_.bytes();
      RETURN_IF_ERROR(usage_.Undo(std::move(changes)));
      if (before >= after + kLeastSaved * plan->Parts().size() &&
          before - after > result.saved) {
        result.saved = before - after;
        result.added = 0;
      } else if (is_whole && !best.has_value() &&
                 plan->HasSharableBesides(id) &&
                 after <= before + bytes->size() / 1000) {
        result.saved = before - std::min(before, after);
        result.added = after - std::min(before, after);
      } else {
        continue;
      }
      result.candidate = candidate.name;
      best = std::move(plan);
      best_candidate = &candidate;
    }
    if (best.has_value()) {
      RETURN_IF_ERROR(options_.apply ? best->Commit(store_) : best->Try());
      RETURN_IF_ERROR(usage_.Take(*best).status());
    }
    // Only now: if it is stopped before, it is tried again.
    for (const Candidate *candidate : tried) Note(id, *candidate, result);
    if (best.has_value()) {
      // A plan that was not taken may have had better forms of its parts, so
      // only of this one they need not be tried.
      for (const ObjectPlan::Part &part : best->Parts()) {
        if (part.id != id && usage_.IsNeeded(part.id)) {
          Note(part.id, *best_candidate, result);
        }
      }
    }
    return result;
  }

 private:
  void Note(const ObjectId &id, const Candidate &candidate, Upgraded &result) {
    tried_[id][candidate.name] = candidate.number;
    if (options_.apply) {
      result.noted.Update(
          store_.NoteTried(id, candidate.name, candidate.number));
    }
  }
  absl::StatusOr<bool> WasTried(const ObjectId &id,
                                const Candidate &candidate) {
    auto [tried, is_new] = tried_.try_emplace(id);
    if (is_new) {
      ASSIGN_OR_RETURN(Tried noted, store_.FindTried(id));
      tried->second = std::move(noted.candidates);
    }
    auto number = tried->second.find(candidate.name);
    return number != tried->second.end() && number->second >= candidate.number;
  }
  absl::StatusOr<std::optional<ObjectPlan>> PlanOf(
      const Candidate &candidate, const std::shared_ptr<const Bytes> &bytes) {
    ASSIGN_OR_RETURN(
        std::shared_ptr<Scratch> scratch,
        Scratch::Make(options_.scratch, MostUnpacked(bytes->size())));
    return candidate.plan(bytes, scratch);
  }

  Store &store_;
  const std::vector<Candidate> &candidates_;
  const UpgradeOptions &options_;
  Usage usage_;
  // As in the store, and with what was tried since.
  absl::flat_hash_map<ObjectId, std::map<std::string, uint32_t>> tried_;
};

absl::StatusOr<std::optional<ObjectPlan>> PlanAsContents(
    const std::shared_ptr<const Bytes> &bytes,
    const std::shared_ptr<Scratch> &scratch) {
  ObjectPlan plan(scratch);
  Content content = {.name = "", .bytes = bytes};
  ContainerFacts facts;
  RETURN_IF_ERROR(PlanContents(plan, std::span(&content, 1),
                               [&](std::span<const Content> inner) {
                                 return PlanContainer(inner[0], scratch, facts);
                               })
                      .status());
  return plan;
}

}  // namespace

std::vector<Candidate> AllCandidates() {
  return {{.name = "contents", .number = 8, .plan = PlanAsContents}};
}

absl::StatusOr<std::vector<Untried>> FindUntried(
    const Store &store, const std::vector<Candidate> &candidates) {
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for, store.AskedFor());
  ASSIGN_OR_RETURN(Usage usage, Usage::Of(store, asked_for));
  std::vector<Untried> untried;
  for (const ObjectId &id : usage.InOrder(asked_for)) {
    ASSIGN_OR_RETURN(Tried tried, store.FindTried(id));
    if (absl::c_all_of(candidates, [&](const Candidate &candidate) {
          auto number = tried.candidates.find(candidate.name);
          return number != tried.candidates.end() &&
                 number->second >= candidate.number;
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
  ASSIGN_OR_RETURN(std::vector<ObjectId> asked_for, store.AskedFor());
  ASSIGN_OR_RETURN(Usage usage, Usage::Of(store, asked_for));
  std::vector<ObjectId> order = usage.InOrder(asked_for);
  Upgrader upgrader(store, candidates, options, std::move(usage));
  for (const ObjectId &id : order) {
    if (!upgrader.IsNeeded(id)) continue;
    ASSIGN_OR_RETURN(bool is_untried, upgrader.IsUntried(id));
    if (!is_untried) continue;
    RETURN_IF_ERROR(report(id, upgrader.Run(id)));
  }
  return absl::OkStatus();
}

}  // namespace refold
