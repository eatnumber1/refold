// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/recompress.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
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
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/disc_functions.h"
#include "refold/disc_set.h"
#include "refold/file_bytes.h"
#include "refold/planner.h"
#include "refold/store.h"
#include "refold/subchannel_codec.h"

namespace refold {
namespace {

// Far more than the sheet of any disc has.
constexpr uint64_t kMaxSheetBytes = uint64_t{1} << 20;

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
  // The file at `place` in names_, which the sheet calls `wanted`, and null,
  // which is noted, if there is none. It stays where it is.
  absl::StatusOr<const NamedFile *absl_nullable> Find(
      std::optional<size_t> place, const std::string &wanted);
  // kInvalidArgument, before it is read, for a file of more than `most` bytes.
  absl::StatusOr<const NamedFile *absl_nonnull> Open(
      const std::string &name,
      uint64_t most = std::numeric_limits<uint64_t>::max());
  // What `write` makes in the empty file that it gets.
  absl::StatusOr<std::shared_ptr<const Bytes>> Make(
      absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &)> write);
  // Counts an object that has to be stored.
  void Count(const ObjectId &id, uint64_t size);
  absl::StatusOr<ObjectId> Keep(std::shared_ptr<const Bytes> bytes);
  absl::Status Add(const NamedFile &file, std::span<const PlannedPiece> pieces);

  Store &store_;
  const RecompressOptions &options_;
  Planner planner_;
  // With its slash, or empty.
  std::string directory_;
  std::vector<std::string> names_;
  // By the name that a file has, what the sheet calls it, if that is another.
  absl::flat_hash_map<std::string, std::string> named_as_;
  // In the order in which they were opened: the sheet is first.
  std::deque<NamedFile> files_;
  absl::flat_hash_set<ObjectId> counted_;
  // What a dry run would have stored for the files to be made from.
  absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>> made_;
  StoredDisc stored_;
};

absl::StatusOr<const NamedFile *absl_nullable> DiscRecompressor::Find(
    std::optional<size_t> place, const std::string &wanted) {
  if (place.has_value()) return Open(names_[*place]);
  if (!absl::c_linear_search(stored_.missing, wanted)) {
    stored_.missing.push_back(wanted);
  }
  return nullptr;
}

absl::StatusOr<const NamedFile *absl_nonnull> DiscRecompressor::Open(
    const std::string &name, uint64_t most) {
  for (const NamedFile &file : files_) {
    if (file.name == name) return &file;
  }
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> bytes,
      OpenFile(bedrock::DirFd::kCwd, absl::StrCat(directory_, name)));
  if (bytes->size() > most) {
    return absl::InvalidArgumentError("far longer than the sheet of a disc");
  }
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  return &files_.emplace_back(name, std::move(bytes), id);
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
                                   std::span<const PlannedPiece> pieces) {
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
                           .named_as = named_as_[file.name]});
  return absl::OkStatus();
}

absl::StatusOr<StoredDisc> DiscRecompressor::Run(std::string_view path) {
  // npos + 1 is 0.
  size_t name_at = path.rfind('/') + 1;
  directory_ = path.substr(0, name_at);
  std::string name(path.substr(name_at));
  ASSIGN_OR_RETURN(const NamedFile *absl_nonnull sheet,
                   Open(name, kMaxSheetBytes));
  std::vector<uint8_t> text(sheet->bytes->size());
  RETURN_IF_ERROR(sheet->bytes->ReadAt(0, text));
  ASSIGN_OR_RETURN(DiscSheet disc,
                   ParseDiscSheet(name, std::string(text.begin(), text.end())));
  ASSIGN_OR_RETURN(names_, NamesIn(bedrock::DirFd::kCwd,
                                   directory_.empty() ? "." : directory_));

  ASSIGN_OR_RETURN(std::vector<std::optional<size_t>> places,
                   FindDiscFiles(disc.sheet, names_));
  std::vector<std::optional<size_t>> forms =
      FindOtherForms(disc.sheet, places, names_);
  std::vector<const NamedFile *absl_nullable> found;
  std::vector<std::shared_ptr<const Bytes>> image_files;
  for (size_t i = 0; i < places.size(); ++i) {
    const std::string &wanted = disc.sheet.files[i].name;
    if (forms[i].has_value()) named_as_[names_[*forms[i]]] = wanted;
    ASSIGN_OR_RETURN(
        found.emplace_back(),
        Find(places[i].has_value() ? places[i] : forms[i], wanted));
    image_files.push_back(found.back() == nullptr ? nullptr
                                                  : found.back()->bytes);
  }
  const NamedFile *absl_nullable subchannel = nullptr;
  if (disc.subchannel_name.has_value()) {
    ASSIGN_OR_RETURN(std::optional<size_t> place,
                     FindDiscFile(*disc.subchannel_name, names_));
    ASSIGN_OR_RETURN(subchannel, Find(place, *disc.subchannel_name));
  }

  ASSIGN_OR_RETURN(DiscPlan plan, PlanDisc(disc.sheet, image_files));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> chd,
                   Make([&](const bedrock::FileDescriptor &out) {
                     return WriteDisc(plan, image_files, out).status();
                   }));
  std::shared_ptr<const Bytes> packed;
  if (subchannel != nullptr) {
    ASSIGN_OR_RETURN(packed, Make([&](const bedrock::FileDescriptor &out) {
                       BytesSource source(*subchannel->bytes);
                       return WriteSubchannel(source, subchannel->bytes->size(),
                                              out)
                           .status();
                     }));
  }

  // The pieces of each file, if it is not stored whole.
  absl::flat_hash_map<const NamedFile *, std::vector<PlannedPiece>> pieces;
  // What the CHD is in place of: the same bytes would be stored only once.
  uint64_t replaced_bytes = 0;
  absl::flat_hash_set<ObjectId> replaced = {sheet->id};
  for (size_t i = 0; i < found.size(); ++i) {
    if (found[i] == nullptr || !replaced.insert(found[i]->id).second) continue;
    for (const DiscPiece &piece : plan.files[i]) {
      if (piece.in_chd) replaced_bytes += piece.size;
    }
  }
  if (chd->size() < replaced_bytes) {
    ASSIGN_OR_RETURN(ObjectId chd_id, Keep(chd));
    for (size_t i = 0; i < found.size(); ++i) {
      if (found[i] == nullptr || found[i] == sheet) continue;
      std::vector<PlannedPiece> planned;
      for (const DiscPiece &piece : plan.files[i]) {
        std::optional<Making> making;
        if (piece.in_chd) {
          making = {.function = ChdImageFunction(),
                    .parameters = ChdImageParameters(piece.offset, piece.size),
                    .inputs = {chd_id}};
        }
        planned.push_back({.size = piece.size, .making = std::move(making)});
      }
      pieces[found[i]] = std::move(planned);
    }
  }
  if (packed != nullptr && packed->size() < subchannel->bytes->size() &&
      !pieces.contains(subchannel) && subchannel != sheet) {
    ASSIGN_OR_RETURN(ObjectId packed_id, Keep(packed));
    pieces[subchannel] = {{.size = subchannel->bytes->size(),
                           .making = Making{.function = SubchannelFunction(),
                                            .parameters = "",
                                            .inputs = {packed_id}}}};
  }

  for (const NamedFile &file : files_) {
    std::vector<PlannedPiece> whole;
    if (file.bytes->size() != 0) {
      whole.push_back({.size = file.bytes->size(), .making = {}});
    }
    auto planned = pieces.find(&file);
    RETURN_IF_ERROR(
        Add(file, planned == pieces.end() ? whole : planned->second));
  }
  if (!options_.dry_run) RETURN_IF_ERROR(planner_.Commit());
  return std::move(stored_);
}

}  // namespace

absl::StatusOr<StoredDisc> RecompressDisc(Store &store,
                                          const std::string &sheet_path,
                                          const RecompressOptions &options) {
  return DiscRecompressor(store, options).Run(sheet_path);
}

}  // namespace refold
