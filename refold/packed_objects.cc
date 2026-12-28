// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/packed_objects.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/scratch_file.h"

namespace refold {

absl::Status PackedObjects::BeginFile(std::string directory,
                                      FindStored find_stored) {
  ASSIGN_OR_RETURN(std::unique_ptr<ScratchFile> file,
                   ScratchFile::Make(std::move(directory)));
  if (computing_ == nullptr) {
    ASSIGN_OR_RETURN(computing_, Computing::Create());
  }
  find_stored_ = std::move(find_stored);
  before_ = std::exchange(now_, {});
  file_before_ = std::exchange(file_, std::move(file));
  packed_bytes_ = 0;
  return absl::OkStatus();
}

const Bytes *absl_nullable PackedObjects::Find(std::string_view function,
                                               const ObjectId &id) {
  std::pair<std::string, ObjectId> key(function, id);
  auto known = now_.find(key);
  if (known != now_.end()) return known->second;
  std::unique_ptr<const Bytes> stored;
  const Bytes *found = nullptr;
  if (auto before = before_.find(key); before != before_.end()) {
    found = before->second;
  } else {
    absl::StatusOr<std::unique_ptr<const Bytes>> in_store =
        find_stored_(function, id);
    bedrock::LogIfFailed(in_store,
                         "what the object was packed to: it is packed again");
    stored = std::move(in_store).value_or(nullptr);
    found = stored.get();
  }
  if (found == nullptr) return nullptr;
  absl::StatusOr<const Bytes *absl_nonnull> copy = file_->AddCopy(*found);
  if (!copy.ok()) {
    bedrock::LogIfFailed(copy,
                         "what the object was packed to: it is packed again");
    return nullptr;
  }
  now_[key] = *copy;
  return *copy;
}

void PackedObjects::Note(std::string_view function, const ObjectId &id,
                         uint64_t size, const Bytes &packed) {
  packed_bytes_ += size;
  now_[{std::string(function), id}] = &packed;
}

}  // namespace refold
