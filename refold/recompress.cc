// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/recompress.h"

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
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/container_plan.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/directory.h"
#include "refold/disc_forms.h"
#include "refold/file_bytes.h"
#include "refold/join_function.h"
#include "refold/member_name.h"
#include "refold/object_plan.h"
#include "refold/packed_objects.h"
#include "refold/rar_archive.h"
#include "refold/scratch.h"
#include "refold/store.h"

namespace refold {
namespace {

// What the store makes the object from by this function, or nullptr.
absl::StatusOr<std::unique_ptr<const Bytes>> FindPacked(
    const Store &store, std::string_view function, const ObjectId &id) {
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store.FindRecipe(id));
  if (!recipe.has_value() || recipe->function != function ||
      recipe->inputs.size() != 1) {
    return nullptr;
  }
  return store.Get(recipe->inputs[0]);
}

// Where what is made of one file lies, and what the files before it were packed
// to.
class FileScratch {
 public:
  static absl::StatusOr<std::unique_ptr<FileScratch>> Make(
      const Store &store, const RecompressOptions &options, uint64_t size) {
    if (options.mode == Mode::kDeep && !options.dry_run) {
      return absl::InvalidArgumentError(
          "The deep archive can only be tried with a dry run yet");
    }
    // The constructor is private.
    std::unique_ptr<FileScratch> made(new FileScratch(options));
    RETURN_IF_ERROR(made->packed().BeginFile(
        options.scratch,
        [&store](std::string_view function, const ObjectId &id) {
          return FindPacked(store, function, id);
        }));
    made->scratch_.emplace(made->packed(),
                           options.most_unpacked.value_or(MostUnpacked(size)),
                           options.mode);
    return made;
  }

  PackedObjects &packed() { return given_ != nullptr ? *given_ : own_; }
  // Make has made it.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  Scratch &scratch() { return *scratch_; }

 private:
  explicit FileScratch(const RecompressOptions &options)
      : given_(options.packed) {}

  PackedObjects *absl_nullable given_;
  // Without one that was given.
  PackedObjects own_;
  std::optional<Scratch> scratch_;
};

struct NamedFile {
  std::string name;
  std::unique_ptr<const Bytes> bytes;
  ObjectId id;
};

// One disc on its way into the store. All that it reads is read once, and what
// it makes is made, before anything is stored.
class DiscRecompressor {
 public:
  static absl::StatusOr<StoredDisc> Run(Store &store, std::string_view path,
                                        const RecompressOptions &options) {
    // Only archives unpack to more than what they are given.
    ASSIGN_OR_RETURN(std::unique_ptr<FileScratch> scratch,
                     FileScratch::Make(store, options, /*size=*/0));
    return DiscRecompressor(store, options, std::move(scratch)).RunOn(path);
  }

 private:
  DiscRecompressor(Store &store, const RecompressOptions &options,
                   absl_nonnull std::unique_ptr<FileScratch> scratch)
      : store_(store),
        options_(options),
        file_scratch_(std::move(scratch)),
        scratch_(file_scratch_->scratch()),
        plan_(scratch_) {}

  absl::StatusOr<StoredDisc> RunOn(std::string_view path);
  absl::StatusOr<DiscFile> Open(const std::string &name);
  // Plans what the files with forms are made from.
  absl::StatusOr<DiscObjects> PlanObjects(DiscForms &forms,
                                          std::span<const std::string> names);
  // Plans a file as these pieces, or as it is without any.
  absl::StatusOr<ObjectId> PlanFile(const NamedFile &file,
                                    std::span<const FormPiece> pieces,
                                    const DiscObjects &objects);

  Store &store_;
  const RecompressOptions &options_;
  // With its slash, or empty.
  std::string directory_;
  // In the order in which they were opened: the sheet is first.
  std::deque<NamedFile> files_;
  // Goes before the files, whose bytes it has slices of.
  absl_nonnull std::unique_ptr<FileScratch> file_scratch_;
  Scratch &scratch_;
  ObjectPlan plan_;
  StoredDisc stored_;
};

absl::StatusOr<DiscFile> DiscRecompressor::Open(const std::string &name) {
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> bytes,
      OpenFile(bedrock::DirFd::kCwd, absl::StrCat(directory_, name)));
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  files_.push_back({.name = name, .bytes = std::move(bytes), .id = id});
  return DiscFile{.bytes = files_.back().bytes.get(), .id = id};
}

absl::StatusOr<DiscObjects> DiscRecompressor::PlanObjects(
    DiscForms &forms, std::span<const std::string> names) {
  auto bytes_of = [&](size_t place) -> const Bytes & {
    return *absl::c_find_if(files_, [&](const NamedFile &file) {
              return file.name == names[place];
            })->bytes;
  };
  ContainerFacts facts;
  ASSIGN_OR_RETURN(std::optional<DiscImage> image,
                   PlanDiscImage(forms, bytes_of, scratch_,
                                 [&](std::span<const Content> inner) {
                                   return PlanContainer(inner[0], options_.mode,
                                                        scratch_, facts);
                                 }));
  DiscObjects objects;
  if (image.has_value()) {
    objects.image = image->id;
    plan_.Add(std::move(image->plan));
  }
  if (forms.chd != nullptr) {
    ASSIGN_OR_RETURN(objects.chd, plan_.Keep(*forms.chd));
  }
  if (forms.subchannel != nullptr) {
    ASSIGN_OR_RETURN(objects.subchannel, plan_.Keep(*forms.subchannel));
  }
  return objects;
}

absl::StatusOr<ObjectId> DiscRecompressor::PlanFile(
    const NamedFile &file, std::span<const FormPiece> pieces,
    const DiscObjects &objects) {
  if (pieces.empty()) return plan_.Keep(*file.bytes);
  std::vector<ObjectId> parts;
  uint64_t offset = 0;
  for (const FormPiece &piece : pieces) {
    ASSIGN_OR_RETURN(const Bytes *bytes, scratch_.objects().AddSlice(
                                             *file.bytes, offset, piece.size));
    offset += piece.size;
    std::optional<Making> making = MakingOf(piece, objects, scratch_);
    if (making.has_value()) {
      stored_.rebuilt_bytes += piece.size;
      ASSIGN_OR_RETURN(parts.emplace_back(),
                       plan_.Make(*std::move(making), *bytes));
    } else {
      ASSIGN_OR_RETURN(parts.emplace_back(), plan_.Keep(*bytes));
    }
  }
  if (parts.size() == 1) return parts.front();
  return plan_.Make({.function = scratch_.Keep(JoinFunction()),
                     .parameters = "",
                     .inputs = std::move(parts)},
                    *file.bytes);
}

absl::StatusOr<StoredDisc> DiscRecompressor::RunOn(std::string_view path) {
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
  ASSIGN_OR_RETURN(
      DiscForms forms,
      MakeDiscForms(
          static_cast<size_t>(sheet - names.begin()), names,
          [&](size_t file) { return Open(names[file]); }, scratch_));
  stored_.missing = std::move(forms.missing);

  ASSIGN_OR_RETURN(DiscObjects objects, PlanObjects(forms, names));
  for (const NamedFile &file : files_) {
    auto place =
        static_cast<size_t>(absl::c_find(names, file.name) - names.begin());
    ASSIGN_OR_RETURN(ObjectId id, PlanFile(file, forms.files[place], objects));
    if (id != file.id) {
      return absl::AbortedError("a file of the disc changed as it was read");
    }
    stored_.files.push_back({.name = file.name,
                             .id = id,
                             .size = file.bytes->size(),
                             .named_as = std::move(forms.named_as[place])});
  }
  std::vector<ObjectId> ids;
  for (const StoredFile &file : stored_.files) ids.push_back(file.id);
  ASSIGN_OR_RETURN(plan_, plan_.WithinLimits(ids, options_.limits));
  if (options_.dry_run) {
    RETURN_IF_ERROR(plan_.Try());
  } else {
    ObjectPlan as_they_are(scratch_);
    for (const NamedFile &file : files_) {
      RETURN_IF_ERROR(as_they_are.Keep(*file.bytes).status());
    }
    RETURN_IF_ERROR(plan_.CommitOr(as_they_are, store_, stored_.fault));
    if (!stored_.fault.ok()) {
      plan_ = std::move(as_they_are);
      stored_.rebuilt_bytes = 0;
    }
    for (const StoredFile &file : stored_.files) {
      RETURN_IF_ERROR(store_.AddRoot(file.id));
    }
  }
  for (const ObjectPlan::Part &part : plan_.Parts()) {
    if (!part.is_made) stored_.stored_bytes += part.size;
  }
  return std::move(stored_);
}

}  // namespace

absl::StatusOr<StoredDisc> RecompressDisc(Store &store,
                                          const std::string &sheet_path,
                                          const RecompressOptions &options) {
  return DiscRecompressor::Run(store, sheet_path, options);
}

bool NamesDisc(std::string_view path) { return IsSheet(path); }

namespace {

struct Archive {
  std::unique_ptr<const Bytes> bytes;
  ObjectId id;
};

struct StoredObjects {
  uint64_t bytes = 0;
  absl::Status fault;
  std::vector<std::pair<ObjectId, uint64_t>> kept;
};

// Stores `files` by `plan`, or as they are if that is no worse. Returns what
// is stored.
absl::StatusOr<StoredObjects> StoreByPlan(Store &store,
                                          std::span<const Archive> files,
                                          std::optional<ObjectPlan> plan,
                                          Scratch &scratch,
                                          const RecompressOptions &options) {
  ObjectPlan as_they_are(scratch);
  for (const Archive &file : files) {
    RETURN_IF_ERROR(as_they_are.Keep(*file.bytes).status());
  }
  if (plan.has_value()) {
    std::vector<ObjectId> ids;
    for (const Archive &file : files) ids.push_back(file.id);
    if (!absl::c_all_of(ids,
                        [&](const ObjectId &id) { return plan->Has(id); })) {
      return absl::AbortedError("the file changed as it was read");
    }
    ASSIGN_OR_RETURN(plan, plan->WithinLimits(ids, options.limits));
  }
  if (!plan.has_value() || !plan->IsBetterThan(as_they_are.stored_bytes())) {
    plan = as_they_are;
  }
  for (const Archive &file : files) {
    if (!plan->Has(file.id)) {
      return absl::AbortedError("the file changed as it was read");
    }
  }
  StoredObjects stored;
  if (options.dry_run) {
    RETURN_IF_ERROR(plan->Try());
  } else {
    RETURN_IF_ERROR(plan->CommitOr(as_they_are, store, stored.fault));
    if (!stored.fault.ok()) plan = std::move(as_they_are);
    for (const Archive &file : files) {
      RETURN_IF_ERROR(store.AddRoot(file.id));
    }
  }
  stored.bytes = plan->stored_bytes();
  for (const ObjectPlan::Part &part : plan->Parts()) {
    if (!part.is_made) stored.kept.emplace_back(part.id, part.size);
  }
  return stored;
}

absl::StatusOr<Archive> OpenArchive(const std::string &path) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                   OpenFile(bedrock::DirFd::kCwd, path));
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  return Archive{.bytes = std::move(bytes), .id = id};
}

// The names of the volumes that belong to the one at `path`, which is among
// them, with its directory.
absl::StatusOr<std::vector<std::string>> VolumesBeside(
    const std::string &path) {
  // npos + 1 is 0.
  size_t name_at = path.rfind('/') + 1;
  std::string directory = path.substr(0, name_at);
  uint64_t set = VolumeSet(std::string_view(path).substr(name_at));
  if (set == 0) return std::vector<std::string>{path};
  ASSIGN_OR_RETURN(
      std::vector<std::string> names,
      NamesIn(bedrock::DirFd::kCwd, directory.empty() ? "." : directory));
  std::erase_if(names,
                [&](std::string_view name) { return VolumeSet(name) != set; });
  std::ranges::sort(names, {}, VolumeNameKey);
  for (std::string &name : names) name = absl::StrCat(directory, name);
  return names;
}

}  // namespace

std::unique_ptr<PackedObjects> NewPackedObjects() {
  return std::make_unique<PackedObjects>();
}

absl::StatusOr<StoredContainer> RecompressContainer(
    Store &store, const std::string &path, const RecompressOptions &options) {
  ASSIGN_OR_RETURN(Archive file, OpenArchive(path));
  StoredContainer stored;
  stored.id = file.id;
  stored.size = file.bytes->size();
  ASSIGN_OR_RETURN(std::unique_ptr<FileScratch> of_file,
                   FileScratch::Make(store, options, stored.size));
  Scratch &scratch = of_file->scratch();
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> plan,
                   PlanContainer({.name = path, .bytes = file.bytes.get()},
                                 options.mode, scratch, stored.facts));
  stored.is_of_no_kind = !plan.has_value() && stored.facts.zips.archives == 0 &&
                         stored.facts.gamecube.unplanned == 0 &&
                         stored.facts.cds.unplanned == 0;
  if (!plan.has_value() && options.mode == Mode::kDeep) {
    plan.emplace(scratch);
    RETURN_IF_ERROR(
        plan->Pack(*file.bytes, std::span(&stored.size, 1)).status());
  }
  if (!plan.has_value() && stored.is_of_no_kind) {
    return absl::InvalidArgumentError(
        "neither a zip archive, nor a CD image, nor an ISO 9660 image, nor a "
        "GameCube disc, nor a raw photo, nor a transport or program "
        "stream with video, "
        "nor a file with JPEG pictures, "
        "nor another video with "
        "H.264 or H.265, nor a WAVE file that is known, nor one with sound "
        "that is packed as on a PlayStation or as CRI ADX, nor one with "
        "data that is packed by Deflate");
  }
  ASSIGN_OR_RETURN(StoredObjects objects,
                   StoreByPlan(store, std::span(&file, 1), std::move(plan),
                               scratch, options));
  stored.stored_bytes = objects.bytes;
  stored.fault = std::move(objects.fault);
  stored.kept = std::move(objects.kept);
  stored.packed_bytes = of_file->packed().packed_bytes();
  return stored;
}

absl::StatusOr<bool> IsRar(const std::string &path) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                   OpenFile(bedrock::DirFd::kCwd, path));
  return !absl::IsInvalidArgument(ReadRarVolume(*bytes).status());
}

absl::StatusOr<StoredRar> RecompressRar(Store &store, const std::string &path,
                                        const RecompressOptions &options) {
  ASSIGN_OR_RETURN(Archive one, OpenArchive(path));
  absl::StatusOr<RarArchive> read = ReadRarVolume(*one.bytes);
  if (absl::IsInvalidArgument(read.status())) return read.status();
  std::vector<std::string> paths = {path};
  std::vector<Archive> volumes;
  volumes.push_back(std::move(one));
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
    can_read = !IsOfUnreadableRar(order.status());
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
  std::vector<const Bytes *absl_nonnull> bytes;
  for (size_t i = 0; i < volumes.size(); ++i) {
    uint64_t size = volumes[i].bytes->size();
    stored.size += size;
    stored.volumes.push_back({.name = paths[i].substr(paths[i].rfind('/') + 1),
                              .id = volumes[i].id,
                              .size = size,
                              .named_as = {}});
    bytes.push_back(volumes[i].bytes.get());
  }
  ASSIGN_OR_RETURN(std::unique_ptr<FileScratch> of_file,
                   FileScratch::Make(store, options, stored.size));
  Scratch &scratch = of_file->scratch();
  std::optional<ObjectPlan> plan;
  if (can_read) {
    ASSIGN_OR_RETURN(
        plan, PlanRarVolumes(bytes, options.mode, scratch, stored.facts));
  } else {
    ++stored.facts.rars.archives;
    ++stored.facts.rars.unreadable_archives;
  }
  ASSIGN_OR_RETURN(
      StoredObjects objects,
      StoreByPlan(store, volumes, std::move(plan), scratch, options));
  stored.stored_bytes = objects.bytes;
  stored.fault = std::move(objects.fault);
  stored.kept = std::move(objects.kept);
  stored.packed_bytes = of_file->packed().packed_bytes();
  return stored;
}

}  // namespace refold
