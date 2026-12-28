// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/opened_objects.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/read_order.h"

namespace refold {
namespace {

class WithInputs : public Bytes {
 public:
  WithInputs(std::unique_ptr<const Bytes> object, OpenedObjects inputs)
      : inputs_(std::move(inputs)), object_(std::move(object)) {}

  uint64_t size() const override { return object_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return object_->ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return object_->PartsFrom(offset, most);
  }

 private:
  OpenedObjects inputs_;
  std::unique_ptr<const Bytes> object_;
};

}  // namespace

OpenedObjects::~OpenedObjects() {
  while (!objects_.empty()) objects_.pop_back();
}

const Bytes &OpenedObjects::Add(std::unique_ptr<const Bytes> object) {
  return *objects_.emplace_back(std::move(object));
}

absl::StatusOr<const Bytes *absl_nonnull> OpenedObjects::AddSlice(
    const Bytes &whole, uint64_t offset, uint64_t size) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> slice,
                   Slice(whole, offset, size));
  return &Add(std::move(slice));
}

absl::StatusOr<const Bytes *absl_nonnull> OpenedObjects::AddJoined(
    std::span<const Bytes *absl_nonnull const> parts) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> joined, refold::Join(parts));
  return &Add(std::move(joined));
}

std::unique_ptr<const Bytes> OpenedObjects::Join(
    std::unique_ptr<const Bytes> object, OpenedObjects inputs) {
  if (inputs.objects_.empty()) return object;
  return std::make_unique<WithInputs>(std::move(object), std::move(inputs));
}

std::unique_ptr<const Bytes> OpenedObjects::Last(OpenedObjects objects) {
  std::unique_ptr<const Bytes> last = std::move(objects.objects_.back());
  objects.objects_.pop_back();
  return Join(std::move(last), std::move(objects));
}

KeptObjects::Lent::~Lent() {
  // The object may go, and its place with it.
  edge_ = ReadOrder::Edge();
  owner_.GiveBack(object_);
}

std::unique_ptr<KeptObjects::Lent> KeptObjects::Lend(Object &object) {
  if (object.borrowers == 0) lent_.splice(lent_.end(), idle_, object.self);
  ++object.borrowers;
  return std::make_unique<Lent>(*this, object);
}

std::unique_ptr<KeptObjects::Lent> KeptObjects::Find(const ObjectId &id,
                                                     bool is_checked) {
  absl::MutexLock lock(mutex_);
  auto found = found_.find(std::pair(id, is_checked));
  return found == found_.end() ? nullptr : Lend(*found->second);
}

std::unique_ptr<KeptObjects::Lent> KeptObjects::Keep(
    const ObjectId &id, bool is_checked, bool stays,
    std::unique_ptr<const Bytes> bytes,
    std::unique_ptr<ReadOrder::Place> place) {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  Object &object = idle_.emplace_back(Object{.name = {id, is_checked},
                                             .stays = stays,
                                             .place = std::move(place),
                                             .bytes = std::move(bytes)});
  object.self = std::prev(idle_.end());
  auto [found, is_new] = found_.try_emplace(object.name, &object);
  if (!is_new) {
    Object &former = *std::exchange(found->second, &object);
    if (former.borrowers == 0) spare.splice(spare.end(), idle_, former.self);
  }
  return Lend(object);
}

void KeptObjects::Clear() {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  found_.clear();
  spare.splice(spare.end(), idle_);
}

void KeptObjects::GiveBack(Object &object) {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  if (--object.borrowers > 0) return;
  auto found = found_.find(object.name);
  bool is_found = found != found_.end() && found->second == &object;
  if (is_found && object.stays) {
    idle_.splice(idle_.end(), lent_, object.self);
    if (idle_.size() <= most_) return;
    found_.erase(idle_.front().name);
    spare.splice(spare.end(), idle_, idle_.begin());
    return;
  }
  if (is_found) found_.erase(found);
  spare.splice(spare.end(), lent_, object.self);
}

}  // namespace refold
