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

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"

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

class KeptObjects::Lent : public Bytes {
 public:
  Lent(KeptObjects &owner, Object &object) : owner_(owner), object_(object) {}
  ~Lent() override;

  uint64_t size() const override { return object_.bytes->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return object_.bytes->ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return object_.bytes->PartsFrom(offset, most);
  }

 private:
  KeptObjects &owner_;
  Object &object_;
};

KeptObjects::Lent::~Lent() { owner_.GiveBack(object_); }

std::unique_ptr<const Bytes> KeptObjects::Lend(Object &object) {
  ++object.borrowers;
  return std::make_unique<Lent>(*this, object);
}

std::unique_ptr<const Bytes> KeptObjects::Find(const ObjectId &id,
                                               bool is_checked) {
  absl::MutexLock lock(mutex_);
  auto found = absl::c_find_if(objects_, [&](const Object &object) {
    return object.is_found && object.id == id &&
           object.is_checked == is_checked;
  });
  if (found == objects_.end()) return nullptr;
  objects_.splice(objects_.end(), objects_, found);
  return Lend(*found);
}

std::unique_ptr<const Bytes> KeptObjects::Keep(
    const ObjectId &id, bool is_checked, std::unique_ptr<const Bytes> bytes) {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  for (Object &object : objects_) {
    if (object.id == id && object.is_checked == is_checked) {
      object.is_found = false;
    }
  }
  objects_.push_back(
      {.id = id, .is_checked = is_checked, .bytes = std::move(bytes)});
  std::unique_ptr<const Bytes> lent = Lend(objects_.back());
  spare = TakeSpare(most_);
  return lent;
}

void KeptObjects::Clear() {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  for (Object &object : objects_) object.is_found = false;
  spare = TakeSpare(0);
}

void KeptObjects::GiveBack(Object &object) {
  std::list<Object> spare;
  absl::MutexLock lock(mutex_);
  --object.borrowers;
  spare = TakeSpare(most_);
}

std::list<KeptObjects::Object> KeptObjects::TakeSpare(size_t most) {
  auto is_idle = [](const Object &object) {
    return object.borrowers == 0 && object.is_found;
  };
  auto idle = static_cast<size_t>(absl::c_count_if(objects_, is_idle));
  std::list<Object> spare;
  for (auto next = objects_.begin(); next != objects_.end();) {
    auto object = next++;
    if (object->borrowers != 0) continue;
    if (object->is_found) {
      if (idle <= most) continue;
      --idle;
    }
    spare.splice(spare.end(), objects_, object);
  }
  return spare;
}

}  // namespace refold
