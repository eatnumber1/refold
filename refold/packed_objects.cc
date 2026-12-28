// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packed_objects.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"

namespace refold {

void PackedObjects::BeginFile(FindStored find_stored, Copy copy) {
  find_stored_ = std::move(find_stored);
  copy_ = std::move(copy);
  before_ = std::exchange(now_, {});
  packed_bytes_ = 0;
}

std::shared_ptr<const Bytes> PackedObjects::Find(std::string_view function,
                                                 const ObjectId &id) {
  std::pair<std::string, ObjectId> key(function, id);
  auto known = now_.find(key);
  if (known != now_.end()) return known->second;
  std::shared_ptr<const Bytes> found;
  if (auto before = before_.find(key); before != before_.end()) {
    found = before->second;
  } else {
    found = find_stored_(function, id).value_or(nullptr);
  }
  if (found == nullptr) return nullptr;
  std::shared_ptr<const Bytes> copy = copy_(*found).value_or(nullptr);
  if (copy != nullptr) now_[key] = copy;
  return copy;
}

void PackedObjects::Note(std::string_view function, const ObjectId &id,
                         uint64_t size, std::shared_ptr<const Bytes> packed) {
  packed_bytes_ += size;
  now_[{std::string(function), id}] = std::move(packed);
}

}  // namespace refold
