// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/recompress.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
#include "bedrock/syscalls.h"
#include "refold/container_plan.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/disc_forms.h"
#include "refold/file_bytes.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/zip_plan.h"

namespace refold {
namespace {

struct NamedFile {
  std::string name;
  std::shared_ptr<const Bytes> bytes;
  ObjectId id;
};

// One disc on its way into the store. All that it reads is read once, and what
// it makes is made, before anything is stored.
class DiscRecompressor {
 public:
  DiscRecompressor(Store &store, const RecompressOptions &options)
      : store_(store), options_(options), planner_(store) {}

  absl::StatusOr<StoredDisc> Run(std::string_view path);

 private:
  absl::StatusOr<DiscFile> Open(const std::string &name);
  // What `write` makes in the empty file that it gets.
  absl::StatusOr<std::shared_ptr<const Bytes>> Make(
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write);
  // Counts an object that has to be stored.
  void Count(const ObjectId &id, uint64_t size);
  absl::StatusOr<ObjectId> Keep(std::shared_ptr<const Bytes> bytes);
  absl::Status Add(const NamedFile &file, std::span<const PlannedPiece> pieces,
                   std::string named_as);

  Store &store_;
  const RecompressOptions &options_;
  Planner planner_;
  // With its slash, or empty.
  std::string directory_;
  // In the order in which they were opened: the sheet is first.
  std::deque<NamedFile> files_;
  absl::flat_hash_set<ObjectId> counted_;
  // What a dry run would have stored for the files to be made from.
  absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>> made_;
  StoredDisc stored_;
};

absl::StatusOr<DiscFile> DiscRecompressor::Open(const std::string &name) {
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> bytes,
      OpenFile(bedrock::DirFd::kCwd, absl::StrCat(directory_, name)));
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  files_.push_back({.name = name, .bytes = bytes, .id = id});
  return DiscFile{.bytes = std::move(bytes), .id = id};
}

absl::StatusOr<std::shared_ptr<const Bytes>> DiscRecompressor::Make(
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, options_.scratch,
                                O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  RETURN_IF_ERROR(write(file));
  return BytesOfFile(std::move(file));
}

void DiscRecompressor::Count(const ObjectId &id, uint64_t size) {
  if (counted_.insert(id).second) stored_.stored_bytes += size;
}

absl::StatusOr<ObjectId> DiscRecompressor::Keep(
    std::shared_ptr<const Bytes> bytes) {
  ASSIGN_OR_RETURN(ObjectId id,
                   options_.dry_run ? IdOf(*bytes) : store_.Put(*bytes));
  Count(id, bytes->size());
  if (options_.dry_run) made_[id] = std::move(bytes);
  return id;
}

absl::Status DiscRecompressor::Add(const NamedFile &file,
                                   std::span<const PlannedPiece> pieces,
                                   std::string named_as) {
  uint64_t offset = 0;
  for (const PlannedPiece &piece : pieces) {
    if (!piece.making.has_value()) {
      ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                       Slice(file.bytes, offset, piece.size));
      ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
      Count(id, piece.size);
    } else if (!options_.dry_run) {
      stored_.rebuilt_bytes += piece.size;
    }
    offset += piece.size;
  }
  ObjectId id = file.id;
  if (options_.dry_run) {
    ASSIGN_OR_RETURN(uint64_t rebuilt, TryPieces(file.bytes, pieces, made_));
    stored_.rebuilt_bytes += rebuilt;
    ASSIGN_OR_RETURN(id, IdOf(*file.bytes));
  } else {
    ASSIGN_OR_RETURN(id, planner_.Add(file.bytes, pieces));
  }
  if (id != file.id) {
    return absl::AbortedError("a file of the disc changed as it was read");
  }
  stored_.files.push_back({.name = file.name,
                           .id = id,
                           .size = file.bytes->size(),
                           .named_as = std::move(named_as)});
  return absl::OkStatus();
}

absl::StatusOr<StoredDisc> DiscRecompressor::Run(std::string_view path) {
  // npos + 1 is 0.
  size_t name_at = path.rfind('/') + 1;
  directory_ = path.substr(0, name_at);
  std::string name(path.substr(name_at));
  ASSIGN_OR_RETURN(
      std::vector<std::string> names,
      NamesIn(bedrock::DirFd::kCwd, directory_.empty() ? "." : directory_));
  auto sheet = absl::c_find(names, name);
  if (sheet == names.end()) {
    return absl::NotFoundError("There is no such file");
  }
  ASSIGN_OR_RETURN(DiscForms forms,
                   MakeDiscForms(
                       static_cast<size_t>(sheet - names.begin()), names,
                       [&](size_t file) { return Open(names[file]); },
                       [&](auto write) { return Make(write); }));
  stored_.missing = std::move(forms.missing);

  std::optional<ObjectId> chd;
  std::optional<ObjectId> subchannel;
  if (forms.chd != nullptr) {
    ASSIGN_OR_RETURN(chd, Keep(forms.chd));
  }
  if (forms.subchannel != nullptr) {
    ASSIGN_OR_RETURN(subchannel, Keep(forms.subchannel));
  }
  for (const NamedFile &file : files_) {
    auto place =
        static_cast<size_t>(absl::c_find(names, file.name) - names.begin());
    std::vector<PlannedPiece> pieces;
    if (auto made = forms.files.find(place); made != forms.files.end()) {
      for (const FormPiece &piece : made->second) {
        pieces.push_back(
            {.size = piece.size, .making = MakingOf(piece, chd, subchannel)});
      }
    } else if (file.bytes->size() != 0) {
      pieces.push_back({.size = file.bytes->size(), .making = {}});
    }
    RETURN_IF_ERROR(Add(file, pieces, forms.named_as[place]));
  }
  if (!options_.dry_run) {
    RETURN_IF_ERROR(planner_.Commit());
    for (const StoredFile &file : stored_.files) {
      RETURN_IF_ERROR(store_.AddRoot(file.id));
    }
  }
  return std::move(stored_);
}

}  // namespace

absl::StatusOr<StoredDisc> RecompressDisc(Store &store,
                                          const std::string &sheet_path,
                                          const RecompressOptions &options) {
  return DiscRecompressor(store, options).Run(sheet_path);
}

bool NamesDisc(std::string_view path) { return IsSheet(path); }

absl::StatusOr<StoredZip> RecompressZip(Store &store, const std::string &path,
                                        const RecompressOptions &options) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> zip,
                   OpenFile(bedrock::DirFd::kCwd, path));
  StoredZip stored;
  stored.size = zip->size();
  ASSIGN_OR_RETURN(stored.id, IdOf(*zip));
  constexpr uint64_t kLeast = uint64_t{1} << 30;
  constexpr uint64_t kTimes = 100;
  ASSIGN_OR_RETURN(
      std::shared_ptr<Scratch> scratch,
      Scratch::Make(options.scratch, options.most_unpacked.value_or(
                                         kLeast + kTimes * stored.size)));
  ASSIGN_OR_RETURN(
      std::optional<ObjectPlan> plan,
      PlanContainer({.name = path, .bytes = zip}, scratch, stored.facts));
  if (!plan.has_value() && stored.facts.archives == 0) {
    return absl::InvalidArgumentError("not a zip archive");
  }
  if (!plan.has_value() || plan->stored_bytes() >= stored.size) {
    plan.emplace(scratch);
    RETURN_IF_ERROR(plan->Keep(zip).status());
  }
  if (!plan->Has(stored.id)) {
    return absl::AbortedError("the archive changed as it was read");
  }
  stored.stored_bytes = plan->stored_bytes();
  if (options.dry_run) {
    RETURN_IF_ERROR(plan->Try());
  } else {
    RETURN_IF_ERROR(plan->Commit(store));
    RETURN_IF_ERROR(store.AddRoot(stored.id));
  }
  return stored;
}

}  // namespace refold
