// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/recompress.h"

#include <fcntl.h>

#include <algorithm>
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
#include "bedrock/span_of.h"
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
#include "refold/member_name.h"
#include "refold/object_plan.h"
#include "refold/packed_objects.h"
#include "refold/planner.h"
#include "refold/rar_archive.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/xz_blocks.h"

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

std::shared_ptr<PackedObjects> NewPackedObjects() {
  return std::make_shared<PackedObjects>();
}

namespace {

// The .xz file that the store makes the object from, or nullptr.
absl::StatusOr<std::shared_ptr<const Bytes>> FindPacked(const Store &store,
                                                        const ObjectId &id) {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store.FindRecipe(id));
  if (!recipe.has_value() || recipe->function != UnxzFunction()->name() ||
      recipe->inputs.size() != 1) {
    return nullptr;
  }
  return store.Get(recipe->inputs[0]);
}

absl::StatusOr<std::shared_ptr<const Bytes>> CopyInto(Scratch &scratch,
                                                      const Bytes &bytes) {
  return scratch.MakeFile([&](const bedrock::FileDescriptor &out) {
    return ForEachBlock(
        bytes,
        [&](uint64_t offset, std::span<const uint8_t> data) -> absl::Status {
          while (!data.empty()) {
            ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                               out, data.data(), data.size(),
                                               static_cast<off_t>(offset)));
            offset += count;
            data = data.subspan(count);
          }
          return absl::OkStatus();
        });
  });
}

std::shared_ptr<PackedObjects> PackedOf(const RecompressOptions &options) {
  return options.packed == nullptr ? NewPackedObjects() : options.packed;
}

// For one file.
absl::StatusOr<std::shared_ptr<Scratch>> MakeScratch(
    const Store &store, const RecompressOptions &options, uint64_t size,
    PackedObjects &packed) {
  ASSIGN_OR_RETURN(
      std::shared_ptr<Scratch> scratch,
      Scratch::Make(options.scratch,
                    options.most_unpacked.value_or(MostUnpacked(size)),
                    &packed));
  // Only plans that have the scratch ask it.
  packed.BeginFile(
      [&store](const ObjectId &id) { return FindPacked(store, id); },
      [&made = *scratch](const Bytes &bytes) { return CopyInto(made, bytes); });
  return scratch;
}

struct Archive {
  std::shared_ptr<const Bytes> bytes;
  ObjectId id;
};

struct StoredObjects {
  uint64_t bytes = 0;
  std::vector<std::pair<ObjectId, uint64_t>> kept;
};

// Stores `files` by `plan`, or as they are if that takes no more. Returns what
// is stored.
absl::StatusOr<StoredObjects> StoreByPlan(
    Store &store, std::span<const Archive> files,
    std::optional<ObjectPlan> plan, const std::shared_ptr<Scratch> &scratch,
    const RecompressOptions &options) {
  ObjectPlan as_they_are(scratch);
  for (const Archive &file : files) {
    RETURN_IF_ERROR(as_they_are.Keep(file.bytes).status());
  }
  if (!plan.has_value() || plan->stored_bytes() >= as_they_are.stored_bytes()) {
    plan = std::move(as_they_are);
  }
  for (const Archive &file : files) {
    if (!plan->Has(file.id)) {
      return absl::AbortedError("the file changed as it was read");
    }
  }
  if (options.dry_run) {
    RETURN_IF_ERROR(plan->Try());
  } else {
    RETURN_IF_ERROR(plan->Commit(store));
    for (const Archive &file : files) {
      RETURN_IF_ERROR(store.AddRoot(file.id));
    }
  }
  StoredObjects stored = {.bytes = plan->stored_bytes(), .kept = {}};
  for (const ObjectPlan::Part &part : plan->Parts()) {
    if (!part.is_made) stored.kept.emplace_back(part.id, part.size);
  }
  return stored;
}

absl::StatusOr<Archive> OpenArchive(const std::string &path) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                   OpenFile(bedrock::DirFd::kCwd, path));
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  return Archive{.bytes = std::move(bytes), .id = id};
}

uint64_t RarSetOf(std::string_view name) {
  std::span<const uint8_t> units = bedrock::BlobOf(name);
  return VolumeSet(std::u16string(units.begin(), units.end()));
}

// The names of the volumes that belong to the one at `path`, which is among
// them, with its directory.
absl::StatusOr<std::vector<std::string>> VolumesBeside(
    const std::string &path) {
  // npos + 1 is 0.
  size_t name_at = path.rfind('/') + 1;
  std::string directory = path.substr(0, name_at);
  uint64_t set = RarSetOf(std::string_view(path).substr(name_at));
  if (set == 0) return std::vector<std::string>{path};
  ASSIGN_OR_RETURN(
      std::vector<std::string> names,
      NamesIn(bedrock::DirFd::kCwd, directory.empty() ? "." : directory));
  std::erase_if(names,
                [&](std::string_view name) { return RarSetOf(name) != set; });
  // Old volumes do not say which one they are: .r99 is before .s00, and .part9
  // before .part10. The first one says that it is.
  std::ranges::sort(names, {}, [](const std::string &name) {
    return std::pair(name.size(), std::string_view(name));
  });
  for (std::string &name : names) name = absl::StrCat(directory, name);
  return names;
}

}  // namespace

absl::StatusOr<StoredContainer> RecompressContainer(
    Store &store, const std::string &path, const RecompressOptions &options) {
  ASSIGN_OR_RETURN(Archive file, OpenArchive(path));
  StoredContainer stored = {.id = file.id,
                            .size = file.bytes->size(),
                            .kept = {},
                            .packed_bytes = 0,
                            .facts = {}};
  std::shared_ptr<PackedObjects> packed = PackedOf(options);
  ASSIGN_OR_RETURN(std::shared_ptr<Scratch> scratch,
                   MakeScratch(store, options, stored.size, *packed));
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                   PlanContainer({.name = path, .bytes = file.bytes}, scratch,
                                 stored.facts));
  if (!plan.has_value() && stored.facts.zips.archives == 0 &&
      stored.facts.gamecube.unplanned == 0 && stored.facts.cds.unplanned == 0) {
    return absl::InvalidArgumentError(
        "neither a zip archive, nor a CD image, nor a GameCube disc, nor a "
        "video with H.264 that is known");
  }
  ASSIGN_OR_RETURN(StoredObjects objects,
                   StoreByPlan(store, std::span(&file, 1), std::move(plan),
                               scratch, options));
  stored.stored_bytes = objects.bytes;
  stored.kept = std::move(objects.kept);
  stored.packed_bytes = packed->packed_bytes();
  return stored;
}

absl::StatusOr<bool> IsRar(const std::string &path) {
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                   OpenFile(bedrock::DirFd::kCwd, path));
  return !absl::IsInvalidArgument(ReadRarVolume(*bytes).status());
}

absl::StatusOr<StoredRar> RecompressRar(Store &store, const std::string &path,
                                        const RecompressOptions &options) {
  ASSIGN_OR_RETURN(Archive one, OpenArchive(path));
  absl::StatusOr<RarArchive> read = ReadRarVolume(*one.bytes);
  if (absl::IsInvalidArgument(read.status())) return read.status();
  std::vector<std::string> paths = {path};
  std::vector<Archive> volumes = {std::move(one)};
  bool can_read = true;
  if (read.ok() && read->is_volume) {
    ASSIGN_OR_RETURN(std::vector<std::string> found, VolumesBeside(path));
    std::vector<Archive> opened;
    std::vector<const Bytes *> bytes;
    for (const std::string &name : found) {
      ASSIGN_OR_RETURN(Archive volume, OpenArchive(name));
      bytes.push_back(volume.bytes.get());
      opened.push_back(std::move(volume));
    }
    absl::StatusOr<std::vector<size_t>> order = OrderOfRarVolumes(bytes);
    // With one that cannot be read, all are stored as they are.
    can_read = !absl::IsInvalidArgument(order.status()) &&
               !absl::IsDataLoss(order.status()) &&
               !absl::IsPermissionDenied(order.status()) &&
               !absl::IsUnimplemented(order.status());
    if (!can_read) {
      order.emplace(bytes.size());
      absl::c_iota(*order, size_t{0});
    }
    RETURN_IF_ERROR(order.status());
    paths.clear();
    volumes.clear();
    for (size_t i : *order) {
      paths.push_back(std::move(found[i]));
      volumes.push_back(std::move(opened[i]));
    }
  }

  StoredRar stored;
  std::vector<std::shared_ptr<const Bytes>> bytes;
  for (size_t i = 0; i < volumes.size(); ++i) {
    uint64_t size = volumes[i].bytes->size();
    stored.size += size;
    stored.volumes.push_back({.name = paths[i].substr(paths[i].rfind('/') + 1),
                              .id = volumes[i].id,
                              .size = size,
                              .named_as = {}});
    bytes.push_back(volumes[i].bytes);
  }
  std::shared_ptr<PackedObjects> packed = PackedOf(options);
  ASSIGN_OR_RETURN(std::shared_ptr<Scratch> scratch,
                   MakeScratch(store, options, stored.size, *packed));
  std::optional<ObjectPlan> plan;
  if (can_read) {
    ASSIGN_OR_RETURN(plan, PlanRarVolumes(bytes, scratch, stored.facts));
  } else {
    ++stored.facts.rars.archives;
    ++stored.facts.rars.unreadable_archives;
  }
  ASSIGN_OR_RETURN(
      StoredObjects objects,
      StoreByPlan(store, volumes, std::move(plan), scratch, options));
  stored.stored_bytes = objects.bytes;
  stored.kept = std::move(objects.kept);
  stored.packed_bytes = packed->packed_bytes();
  return stored;
}

}  // namespace refold
