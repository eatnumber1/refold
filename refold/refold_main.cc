// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// refold: the command-line tool over the core library. What decides which bytes
// an object has is in the library, never here (DESIGN.md, "The core library,
// librefold"); refold_goes_through_the_core_test checks what this depends on.

#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "nlohmann/json.hpp"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/note.h"
#include "refold/core/place.h"
#include "refold/core/recipe.h"
#include "refold/file_bytes.h"
#include "refold/functions.h"
#include "refold/ingest.h"
#include "refold/materialize.h"
#include "refold/read_limits.h"
#include "refold/recompress.h"
#include "refold/refold_commit.h"
#include "refold/store.h"
#include "refold/upgrade.h"

ABSL_FLAG(std::string, store, "", "the directory of the store");
ABSL_FLAG(std::string, range, "",
          "for cat: BEGIN-END, the bytes from BEGIN to before END");
ABSL_FLAG(std::vector<std::string>, archives, {},
          "for ingest: archives, or directories that have some, separated by "
          "commas; a file of the tree that one of them has is made from it");
ABSL_FLAG(uint64_t, checkpoint_spacing,
          refold::IngestOptions().checkpoint_spacing.bytes,
          "for ingest: how many bytes of a long block of an archive a read may "
          "have to unpack before it finds what it wants; fewer make reads "
          "faster and the store larger");
ABSL_FLAG(double, checkpoint_seconds,
          refold::IngestOptions().checkpoint_spacing.seconds,
          "for ingest: about how many seconds of a processor core that may "
          "take, by an estimate for each method");
ABSL_FLAG(bool, dry_run, false,
          "for put, ingest, recompress, materialize, restore, forget, gc, "
          "upgrade, undo and limits: say what would be done, and do nothing");
ABSL_FLAG(
    std::string, mode, "",
    "for put, locate, ingest and upgrade: normal, or deep for the deep "
    "archive, where only the size counts and reading may take any time. "
    "Without it a file or tree keeps its mode, and a new one is normal. "
    "One that is there as normal gets deep by upgrade alone. For recompress, "
    "deep only with --dry_run yet");
ABSL_FLAG(bool, apply, false,
          "for upgrade: take each smaller form that is found; the former one "
          "stays until gc --delete");
ABSL_FLAG(bool, delete, false,
          "for gc: remove for good what nothing needs, instead of listing it");
ABSL_FLAG(std::optional<absl::Duration>, open, std::nullopt,
          "for limits: the longest that a read at a new place in a file may "
          "take, such as 10s");
ABSL_FLAG(std::optional<absl::Duration>, play, std::nullopt,
          "for limits: the same for sound and films");
ABSL_FLAG(std::optional<uint32_t>, cores, std::nullopt,
          "for limits: how many processor cores one read may use");

namespace refold {
namespace {

constexpr int kAllDone = 0;
constexpr int kSomeFailed = 1;
constexpr int kBadUsage = 2;

using Json = nlohmann::ordered_json;
using Arguments = std::span<char *const>;

absl::Status Write(std::string_view bytes) {
  if (absl::PrintF("%s", bytes) >= 0) return absl::OkStatus();
  return absl::UnavailableError("The output cannot be written");
}
absl::Status WriteLine(const Json &line) {
  return Write(absl::StrCat(line.dump(), "\n"));
}

absl::StatusOr<ObjectId> ParseId(std::string_view text) {
  std::optional<ObjectId> id = ObjectId::FromHex(text);
  if (id.has_value()) return *id;
  return absl::InvalidArgumentError(
      absl::StrCat("Not the id of an object: ", bedrock::EscapeBytes(text)));
}

std::string_view NameOf(Mode mode) {
  return mode == Mode::kDeep ? "deep" : "normal";
}
// kInvalidArgument for what is no mode.
absl::StatusOr<std::optional<Mode>> ModeAskedFor() {
  std::string text = absl::GetFlag(FLAGS_mode);
  if (text.empty()) return std::nullopt;
  for (Mode mode : {Mode::kNormal, Mode::kDeep}) {
    if (text == NameOf(mode)) return mode;
  }
  return absl::InvalidArgumentError("--mode is neither normal nor deep");
}

absl::StatusOr<Mode> ModeToPlanFor() {
  ASSIGN_OR_RETURN(std::optional<Mode> mode, ModeAskedFor());
  return mode.value_or(Mode::kNormal);
}

// Asks for the object, and says which mode it has if one was asked for: it may
// have been there in another.
absl::Status Keep(Store &store, const ObjectId &id, Json &line) {
  ASSIGN_OR_RETURN(std::optional<Mode> mode, ModeAskedFor());
  RETURN_IF_ERROR(store.AddRoot(id, /*is_manifest=*/false, mode));
  if (!mode.has_value()) return absl::OkStatus();
  ASSIGN_OR_RETURN(Mode present, store.ModeOf(id));
  line["mode"] = NameOf(present);
  return absl::OkStatus();
}

absl::Status Put(Store &store, std::string_view path) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   OpenFile(bedrock::DirFd::kCwd, path));
  bool dry_run = absl::GetFlag(FLAGS_dry_run);
  ASSIGN_OR_RETURN(ObjectId id, dry_run ? IdOf(*file) : store.Put(*file));
  Json line = {{"object", id.Hex()},
               {"path", bedrock::EscapeBytes(path)},
               {"size", file->size()}};
  if (!dry_run) RETURN_IF_ERROR(Keep(store, id, line));
  return WriteLine(line);
}

absl::Status Locate(Store &store, std::string_view path) {
  Json line = {{"object", ""}, {"path", bedrock::EscapeBytes(path)}};
  ObjectId id;
  if (absl::GetFlag(FLAGS_dry_run)) {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                     OpenFile(bedrock::DirFd::kCwd, path));
    ASSIGN_OR_RETURN(id, IdOf(*file));
  } else {
    ASSIGN_OR_RETURN(id, store.Locate(std::string(path)));
    RETURN_IF_ERROR(Keep(store, id, line));
  }
  line["object"] = id.Hex();
  return WriteLine(line);
}

std::vector<std::string> Escaped(std::vector<std::string> texts) {
  for (std::string &text : texts) text = bedrock::EscapeBytes(text);
  return texts;
}

absl::Status Ingest(Store &store, std::string_view path) {
  std::vector<std::string> archives = absl::GetFlag(FLAGS_archives);
  bool has_archives = !archives.empty();
  ASSIGN_OR_RETURN(std::optional<Mode> mode, ModeAskedFor());
  ASSIGN_OR_RETURN(
      IngestedTree tree,
      IngestTree(store, std::string(path),
                 {.store_path = absl::GetFlag(FLAGS_store),
                  .archives = std::move(archives),
                  .dry_run = absl::GetFlag(FLAGS_dry_run),
                  .mode = mode,
                  .checkpoint_spacing = {
                      .bytes = absl::GetFlag(FLAGS_checkpoint_spacing),
                      .seconds = absl::GetFlag(FLAGS_checkpoint_seconds)}}));
  for (const SearchedArchive &archive : tree.archives) {
    Json line = {{"archive", bedrock::EscapeBytes(archive.path)},
                 {"object", archive.id.Hex()},
                 {"files", archive.files},
                 {"needed", archive.is_needed},
                 {"stored", archive.is_stored},
                 {"problems", Escaped(archive.problems)}};
    if (!archive.located.empty()) {
      line["located"] = bedrock::EscapeBytes(archive.located);
    }
    RETURN_IF_ERROR(WriteLine(line));
  }
  for (const LooseFile &file : tree.loose) {
    RETURN_IF_ERROR(WriteLine({{"path", bedrock::EscapeBytes(file.path)},
                               {"size", file.size},
                               {"loose", bedrock::EscapeBytes(file.reason)}}));
  }
  Json line = {{"tree", bedrock::EscapeBytes(path)},
               {"manifest", tree.manifest.Hex()},
               {"inodes", tree.inodes},
               {"size", tree.bytes},
               {"not_looked_for", Escaped(tree.not_looked_for)}};
  if (has_archives) {
    line["checkpoint_size"] = tree.checkpoint_bytes;
    line["size_from_archives"] = tree.from_archives;
  }
  if (mode.has_value() && !absl::GetFlag(FLAGS_dry_run)) {
    ASSIGN_OR_RETURN(Mode present, store.ModeOf(tree.manifest));
    line["mode"] = NameOf(present);
  }
  return WriteLine(line);
}

absl::Status Materialize(Store &store, std::string_view text,
                         std::string_view path) {
  ASSIGN_OR_RETURN(ObjectId id, ParseId(text));
  ASSIGN_OR_RETURN(MaterializedTree tree,
                   MaterializeTree(store, id, std::string(path),
                                   absl::GetFlag(FLAGS_dry_run)));
  for (const Difference &one : tree.differences) {
    RETURN_IF_ERROR(WriteLine({{"path", bedrock::EscapeBytes(one.path)},
                               {"differs", bedrock::EscapeBytes(one.what)}}));
  }
  RETURN_IF_ERROR(
      WriteLine({{"tree", bedrock::EscapeBytes(path)},
                 {"manifest", id.Hex()},
                 {"inodes", tree.inodes},
                 {"size", tree.bytes},
                 {"differences", tree.differences.size()},
                 {"not_looked_for", Escaped(tree.not_looked_for)}}));
  if (tree.differences.empty()) return absl::OkStatus();
  return absl::FailedPreconditionError(
      absl::GetFlag(FLAGS_dry_run)
          ? "Not every file can be made"
          : "The tree is made, but not everything is as it was recorded");
}

// The last line of what is stored. After a fault it is stored as it is, but the
// command fails.
absl::Status WriteStored(Json line, const absl::Status &fault) {
  if (!fault.ok()) line["fault"] = bedrock::EscapeBytes(fault.ToString());
  RETURN_IF_ERROR(WriteLine(line));
  return fault;
}

absl::Status RecompressSheet(Store &store, std::string_view path) {
  ASSIGN_OR_RETURN(Mode mode, ModeToPlanFor());
  absl::StatusOr<StoredDisc> disc =
      RecompressDisc(store, std::string(path),
                     {.scratch = absl::GetFlag(FLAGS_store),
                      .dry_run = absl::GetFlag(FLAGS_dry_run),
                      .mode = mode});
  Json line = {{"disc", bedrock::EscapeBytes(path)}, {"ok", disc.ok()}};
  if (!disc.ok()) {
    line["error"] = bedrock::EscapeBytes(disc.status().ToString());
    RETURN_IF_ERROR(WriteLine(line));
    return disc.status();
  }
  uint64_t size = 0;
  for (const StoredFile &file : disc->files) {
    size += file.size;
    Json object = {{"object", file.id.Hex()},
                   {"name", bedrock::EscapeBytes(file.name)},
                   {"size", file.size}};
    if (!file.named_as.empty()) {
      object["named_as"] = bedrock::EscapeBytes(file.named_as);
    }
    RETURN_IF_ERROR(WriteLine(object));
  }
  line["size"] = size;
  line["stored_size"] = disc->stored_bytes;
  line["rebuilt_size"] = disc->rebuilt_bytes;
  line["missing"] = Json::array();
  for (const std::string &name : disc->missing) {
    line["missing"].push_back(bedrock::EscapeBytes(name));
  }
  return WriteStored(std::move(line), disc->fault);
}

void AddZipFacts(const ZipFacts &facts, Json &line) {
  line["archives"] = facts.archives;
  line["archives_without_directory"] = facts.without_directory;
  line["members"] = facts.members;
  line["stored_members"] = facts.stored_members;
  line["rebuilt_members"] = facts.rebuilt_members;
  line["cut_members"] = facts.cut_members;
  line["unpredictable_members"] = facts.unpredictable_members;
  line["damaged_members"] = facts.damaged_members;
  line["too_long_members"] = facts.too_long_members;
  line["other_members"] = facts.other_members;
  line["rebuilt_size"] = facts.rebuilt_bytes;
  line["record_size"] = facts.record_bytes;
}

void AddJpegFacts(const JpegFacts &facts, Json &line) {
  if (facts.files == 0) return;
  line["files_with_jpegs"] = facts.files;
  line["jpegs"] = facts.pictures;
  line["jpeg_scans_size"] = facts.scan_bytes;
  line["jpeg_records_size"] = facts.record_bytes;
}

void AddVideoFacts(const VideoFacts &facts, Json &line) {
  if (facts.files == 0) return;
  line["videos"] = facts.files;
  line["video_slices"] = facts.slices;
  line["video_slices_size"] = facts.slice_bytes;
  line["video_records_size"] = facts.record_bytes;
}

// `kind` is "transport" or "program".
void AddTransportFacts(const TransportFacts &facts, std::string_view kind,
                       Json &line) {
  if (facts.files == 0) return;
  line[absl::StrCat(kind, "_streams")] = facts.files;
  line[absl::StrCat(kind, "_headers_size")] = facts.header_bytes;
  line[absl::StrCat(kind, "_records_size")] = facts.record_bytes;
}

void AddPhotoFacts(const RawPhotoFacts &facts, Json &line) {
  if (facts.files + facts.other_pictures == 0) return;
  line["raw_photos"] = facts.files;
  line["sensor_pictures"] = facts.pictures;
  line["sensor_pictures_size"] = facts.picture_bytes;
  line["sensor_records_size"] = facts.record_bytes;
  line["other_pictures"] = facts.other_pictures;
  line["tiled_pictures"] = facts.tiled_pictures;
  line["pictures_of_original"] = facts.pictures_of_original;
  line["made_tiles"] = facts.made_tiles;
  line["kept_tiles"] = facts.kept_tiles;
  line["originals"] = facts.originals;
  line["originals_size"] = facts.original_bytes;
  line["originals_packed_size"] = facts.original_packed_bytes;
  line["originals_record_size"] = facts.original_record_bytes;
  line["other_originals"] = facts.other_originals;
}

void AddWaveFacts(const WaveFacts &facts, Json &line) {
  if (facts.files == 0) return;
  line["waves"] = facts.files;
  line["wave_samples_size"] = facts.sample_bytes;
}

void AddIsoFacts(const IsoFacts &facts, Json &line) {
  if (facts.images == 0) return;
  line["iso_images"] = facts.images;
  line["iso_files"] = facts.files;
  line["iso_files_size"] = facts.file_bytes;
}

void AddRarFacts(const RarFacts &facts, Json &line) {
  line["archives"] = facts.archives;
  line["unreadable_archives"] = facts.unreadable_archives;
  line["members"] = facts.members;
  line["stored_members"] = facts.stored_members;
  line["rebuilt_members"] = facts.rebuilt_members;
  line["unpredictable_members"] = facts.unpredictable_members;
  line["damaged_members"] = facts.damaged_members;
  line["too_long_members"] = facts.too_long_members;
  line["other_members"] = facts.other_members;
  line["rebuilt_size"] = facts.rebuilt_bytes;
  line["record_size"] = facts.record_bytes;
}

void AddGameCubeFacts(const GameCubeFacts &facts, Json &line) {
  if (facts.discs + facts.unplanned == 0) return;
  line["gamecube_discs"] = facts.discs;
  line["gczs"] = facts.gczs;
  line["padding_size"] = facts.padding_bytes;
  line["filled_size"] = facts.filled_bytes;
  line["gcz_blocks"] = facts.gcz_blocks;
  line["kept_gcz_blocks"] = facts.kept_gcz_blocks;
  line["unplanned_discs"] = facts.unplanned;
}

void AddCdImageFacts(const CdImageFacts &facts, Json &line) {
  if (facts.images + facts.unplanned == 0) return;
  line["cd_images"] = facts.images;
  line["cd_sectors"] = facts.sectors;
  line["cd_audio_sectors"] = facts.audio_sectors;
  line["cd_whole_sectors"] = facts.whole_sectors;
  line["unplanned_cd_images"] = facts.unplanned;
}

// How many of those bytes the files before this one are made from too. CDs do
// not count.
uint64_t SharedBytes(const std::vector<std::pair<ObjectId, uint64_t>> &kept) {
  static absl::NoDestructor<absl::flat_hash_set<ObjectId>> kept_before;
  uint64_t shared = 0;
  for (const auto &[id, size] : kept) {
    if (!kept_before->insert(id).second) shared += size;
  }
  return shared;
}

// The store's own, or the usual ones.
absl::StatusOr<ReadLimits> LimitsOf(const Store &store) {
  ASSIGN_OR_RETURN(std::string text, store.ReadLimitsFile());
  absl::StatusOr<ReadLimits> limits = ParseReadLimits(text);
  if (limits.ok()) return limits;
  return absl::FailedPreconditionError(absl::StrCat(
      "The limits of the store cannot be read: ", limits.status().message()));
}

bool AnyLimitIsGiven() {
  return absl::GetFlag(FLAGS_open).has_value() ||
         absl::GetFlag(FLAGS_play).has_value() ||
         absl::GetFlag(FLAGS_cores).has_value();
}

// Shows them, after it changed those that are given.
absl::Status ShowLimits(Store &store) {
  absl::StatusOr<ReadLimits> limits = LimitsOf(store);
  std::optional<absl::Duration> open = absl::GetFlag(FLAGS_open);
  std::optional<absl::Duration> play = absl::GetFlag(FLAGS_play);
  std::optional<uint32_t> cores = absl::GetFlag(FLAGS_cores);
  if (!limits.ok()) {
    // All of them in place of what cannot be read.
    if (!open.has_value() || !play.has_value() || !cores.has_value()) {
      return limits.status();
    }
    limits.emplace();
  }
  if (open.has_value()) limits->seconds = absl::ToDoubleSeconds(*open);
  if (play.has_value()) limits->playing_seconds = absl::ToDoubleSeconds(*play);
  if (cores.has_value()) limits->cores = *cores;
  RETURN_IF_ERROR(CheckReadLimits(*limits));
  if (AnyLimitIsGiven() && !absl::GetFlag(FLAGS_dry_run)) {
    RETURN_IF_ERROR(store.WriteLimitsFile(ReadLimitsText(*limits)));
  }
  Json line = {
      {"open", absl::FormatDuration(absl::Seconds(limits->seconds))},
      {"play", absl::FormatDuration(absl::Seconds(limits->playing_seconds))},
      {"cores", limits->cores}};
  for (const Takes &takes : limits->takes) {
    line["takes"][takes.function] = takes.times;
  }
  return WriteLine(line);
}

absl::StatusOr<RecompressOptions> OptionsForFile(const Store &store) {
  ASSIGN_OR_RETURN(ReadLimits limits, LimitsOf(store));
  ASSIGN_OR_RETURN(Mode mode, ModeToPlanFor());
  bool dry_run = absl::GetFlag(FLAGS_dry_run);
  static const absl::NoDestructor packed(NewPackedObjects());
  return RecompressOptions{.scratch = absl::GetFlag(FLAGS_store),
                           .dry_run = dry_run,
                           .mode = mode,
                           .packed = dry_run ? packed->get() : nullptr,
                           .limits = limits};
}

absl::Status RecompressFile(Store &store, std::string_view path) {
  ASSIGN_OR_RETURN(RecompressOptions options, OptionsForFile(store));
  absl::StatusOr<StoredContainer> stored =
      RecompressContainer(store, std::string(path), options);
  if (!stored.ok()) {
    RETURN_IF_ERROR(WriteLine(
        {{"file", bedrock::EscapeBytes(path)},
         {"ok", false},
         {"error", bedrock::EscapeBytes(stored.status().ToString())}}));
    return stored.status();
  }
  const ContainerFacts &facts = stored->facts;
  bool is_zip = facts.zips.archives != 0;
  bool is_cd = facts.cds.images + facts.cds.unplanned != 0;
  bool is_disc = facts.gamecube.discs + facts.gamecube.unplanned != 0;
  bool is_video = facts.videos.files + facts.transports.files +
                      facts.program_streams.files !=
                  0;
  Json line = {{facts.is_of_parts         ? "file"
                : facts.is_iso            ? "iso_image"
                : is_zip                  ? "zip"
                : is_cd                   ? "cd_image"
                : is_disc                 ? "gamecube"
                : facts.photos.files != 0 ? "raw_photo"
                : facts.jpegs.files != 0 && facts.videos.files == 0 ? "jpeg"
                : is_video                                          ? "video"
                : stored->is_of_no_kind                             ? "other"
                                                                    : "file",
                bedrock::EscapeBytes(path)},
               {"ok", true},
               {"object", stored->id.Hex()},
               {"size", stored->size},
               {"stored_size", stored->stored_bytes}};
  line["shared_size"] = SharedBytes(stored->kept);
  if (is_zip) AddZipFacts(facts.zips, line);
  if (facts.rars.archives != 0) AddRarFacts(facts.rars, line["rars"]);
  AddGameCubeFacts(facts.gamecube, line);
  AddCdImageFacts(facts.cds, line);
  AddPhotoFacts(facts.photos, line);
  AddTransportFacts(facts.transports, "transport", line);
  AddTransportFacts(facts.program_streams, "program", line);
  AddJpegFacts(facts.jpegs, line);
  AddVideoFacts(facts.videos, line);
  AddWaveFacts(facts.waves, line);
  AddIsoFacts(facts.isos, line);
  line["packed_size"] = stored->packed_bytes;
  return WriteStored(std::move(line), stored->fault);
}

absl::Status RecompressRarFile(Store &store, std::string_view path) {
  ASSIGN_OR_RETURN(RecompressOptions options, OptionsForFile(store));
  absl::StatusOr<StoredRar> rar =
      RecompressRar(store, std::string(path), options);
  Json line = {{"rar", bedrock::EscapeBytes(path)}, {"ok", rar.ok()}};
  if (!rar.ok()) {
    line["error"] = bedrock::EscapeBytes(rar.status().ToString());
    RETURN_IF_ERROR(WriteLine(line));
    return rar.status();
  }
  for (const StoredFile &volume : rar->volumes) {
    RETURN_IF_ERROR(WriteLine({{"object", volume.id.Hex()},
                               {"name", bedrock::EscapeBytes(volume.name)},
                               {"size", volume.size}}));
  }
  line["volumes"] = rar->volumes.size();
  line["size"] = rar->size;
  line["stored_size"] = rar->stored_bytes;
  line["shared_size"] = SharedBytes(rar->kept);
  AddRarFacts(rar->facts.rars, line);
  if (rar->facts.zips.archives != 0) AddZipFacts(rar->facts.zips, line["zips"]);
  AddGameCubeFacts(rar->facts.gamecube, line);
  AddCdImageFacts(rar->facts.cds, line);
  AddPhotoFacts(rar->facts.photos, line);
  AddTransportFacts(rar->facts.transports, "transport", line);
  AddTransportFacts(rar->facts.program_streams, "program", line);
  AddJpegFacts(rar->facts.jpegs, line);
  AddVideoFacts(rar->facts.videos, line);
  AddWaveFacts(rar->facts.waves, line);
  AddIsoFacts(rar->facts.isos, line);
  line["packed_size"] = rar->packed_bytes;
  return WriteStored(std::move(line), rar->fault);
}

// A disc is named by its sheet, and a rar archive by any of its volumes.
// Anything else says itself what it is.
absl::Status Recompress(Store &store, std::string_view path) {
  if (NamesDisc(path)) return RecompressSheet(store, path);
  // A file that cannot be read fails there again.
  absl::StatusOr<bool> is_rar = IsRar(std::string(path));
  return is_rar.ok() && *is_rar ? RecompressRarFile(store, path)
                                : RecompressFile(store, path);
}

absl::Status Cat(Store &store, std::string_view text) {
  ASSIGN_OR_RETURN(ObjectId id, ParseId(text));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, store.Get(id));
  auto write = [](uint64_t /*offset*/, std::span<const uint8_t> data) {
    return Write(std::string(data.begin(), data.end()));
  };
  std::string range = absl::GetFlag(FLAGS_range);
  if (range.empty()) return ReadWhole(*bytes, id, write);

  std::vector<std::string_view> ends = absl::StrSplit(range, '-');
  uint64_t begin = 0;
  uint64_t end = 0;
  if (ends.size() != 2 || !absl::SimpleAtoi(ends[0], &begin) ||
      !absl::SimpleAtoi(ends[1], &end) || begin > end) {
    return absl::InvalidArgumentError("--range is not BEGIN-END");
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> part,
                   Slice(*bytes, begin, end - begin));
  return ForEachBlock(*part, write);
}

absl::Status Explain(Store &store, std::string_view text) {
  ASSIGN_OR_RETURN(ObjectId whole, ParseId(text));
  std::deque<ObjectId> next = {whole};
  absl::flat_hash_set<ObjectId> seen = {whole};
  while (!next.empty()) {
    ObjectId id = next.front();
    next.pop_front();
    ASSIGN_OR_RETURN(bool is_stored, store.IsStored(id));
    ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store.FindRecipe(id));
    ASSIGN_OR_RETURN(std::optional<Place> place, store.FindPlace(id));
    if (!is_stored && !recipe.has_value() && !place.has_value()) {
      return absl::NotFoundError(
          absl::StrCat("The store does not have object ", id.Hex()));
    }
    Json line = {{"object", id.Hex()}, {"stored", is_stored}};
    if (place.has_value()) line["file"] = bedrock::EscapeBytes(place->path);
    if (recipe.has_value()) {
      std::vector<std::string> inputs;
      for (const ObjectId &input : recipe->inputs) {
        inputs.push_back(input.Hex());
        if (seen.insert(input).second) next.push_back(input);
      }
      line["size"] = recipe->size;
      line["recipe"] = {
          {"function", recipe->function},
          {"version", recipe->version},
          {"parameters", bedrock::EscapeBytes(recipe->parameters)},
          {"inputs", std::move(inputs)},
          {"proved_by", bedrock::EscapeBytes(recipe->proved_by)}};
    }
    RETURN_IF_ERROR(WriteLine(line));
  }
  return absl::OkStatus();
}

// All that the store has if none is named.
absl::Status Verify(Store &store, std::span<const std::string> texts) {
  std::vector<ObjectId> ids;
  if (texts.empty()) {
    ASSIGN_OR_RETURN(ids, store.List());
  }
  uint64_t failed = 0;
  for (const std::string &text : texts) {
    absl::StatusOr<ObjectId> id = ParseId(text);
    if (id.ok()) {
      ids.push_back(*id);
      continue;
    }
    ++failed;
    RETURN_IF_ERROR(
        WriteLine({{"object", bedrock::EscapeBytes(text)},
                   {"ok", false},
                   {"error", bedrock::EscapeBytes(id.status().ToString())}}));
  }
  RETURN_IF_ERROR(store.VerifyEach(
      ids, [&](const ObjectId &id, const absl::Status &status) {
        Json line = {{"object", id.Hex()}, {"ok", status.ok()}};
        if (!status.ok()) {
          ++failed;
          line["error"] = bedrock::EscapeBytes(status.ToString());
        }
        return WriteLine(line);
      }));
  if (failed == 0) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat(failed, " objects failed"));
}

absl::Status Restore(Store &store, std::string_view text) {
  ASSIGN_OR_RETURN(ObjectId id, ParseId(text));
  ASSIGN_OR_RETURN(std::optional<Recipe> recipe, store.FindRecipe(id));
  if (!recipe.has_value()) {
    return absl::FailedPreconditionError(
        absl::StrCat("Object ", id.Hex(), " has no recipe"));
  }
  if (!absl::GetFlag(FLAGS_dry_run)) RETURN_IF_ERROR(store.Restore(id));
  return WriteLine({{"object", id.Hex()}, {"size", recipe->size}});
}

absl::Status Forget(Store &store, std::string_view text) {
  ASSIGN_OR_RETURN(ObjectId id, ParseId(text));
  if (!absl::GetFlag(FLAGS_dry_run)) RETURN_IF_ERROR(store.RemoveRoot(id));
  return WriteLine({{"object", id.Hex()}});
}

// Of what these roots need, or of all if none is named. Without a flag it only
// lists what it would try: how small a form is, nobody knows before it was
// made, and that takes long.
absl::Status UpgradeRoots(Store &store, std::span<const std::string> texts) {
  const std::vector<Candidate> kCandidates = AllCandidates();
  bool applies = absl::GetFlag(FLAGS_apply) && !absl::GetFlag(FLAGS_dry_run);
  ASSIGN_OR_RETURN(ReadLimits limits, LimitsOf(store));
  UpgradeOptions options = {.scratch = absl::GetFlag(FLAGS_store),
                            .apply = applies,
                            .limits = limits};
  for (const std::string &text : texts) {
    ASSIGN_OR_RETURN(options.roots.emplace_back(), ParseId(text));
  }
  ASSIGN_OR_RETURN(std::optional<Mode> mode, ModeAskedFor());
  if (mode.has_value()) {
    if (options.roots.empty()) {
      return absl::InvalidArgumentError(
          "--mode is only for the files and trees that are named");
    }
    // All of them are looked up before the mode of any is changed.
    for (const ObjectId &id : options.roots) {
      RETURN_IF_ERROR(store.AskedForBy(id).status());
    }
    for (const ObjectId &id : options.roots) {
      options.modes[id] = *mode;
      if (applies) RETURN_IF_ERROR(store.SetMode(id, *mode));
    }
  }
  if (!applies && !absl::GetFlag(FLAGS_dry_run)) {
    uint64_t size = 0;
    ASSIGN_OR_RETURN(std::vector<Untried> untried,
                     FindUntried(store, kCandidates, options));
    for (const Untried &one : untried) {
      size += one.bytes;
      RETURN_IF_ERROR(
          WriteLine({{"object", one.id.Hex()}, {"stored", one.bytes}}));
    }
    return WriteLine({{"untried", untried.size()}, {"stored", size}});
  }
  uint64_t failed = 0;
  uint64_t saved = 0;
  uint64_t added = 0;
  absl::Status not_noted = absl::OkStatus();
  RETURN_IF_ERROR(Upgrade(
      store, kCandidates, options,
      [&](const ObjectId &id, const absl::StatusOr<Upgraded> &result) {
        Json line = {{"object", id.Hex()}};
        if (result.ok()) {
          saved += result->saved;
          line["saved"] = result->saved;
          added += result->added;
          if (result->added != 0) line["added"] = result->added;
          if (!result->candidate.empty()) line["candidate"] = result->candidate;
          if (!result->noted.ok()) {
            line["not_noted"] = bedrock::EscapeBytes(result->noted.ToString());
            if (not_noted.ok()) not_noted = result->noted;
          }
        } else {
          ++failed;
          line["error"] = bedrock::EscapeBytes(result.status().ToString());
        }
        return WriteLine(line);
      }));
  RETURN_IF_ERROR(
      WriteLine({{"applied", applies}, {"saved", saved}, {"added", added}}));
  // What that tried is tried again, but no form is lost.
  if (failed == 0) return not_noted;
  return absl::DataLossError(
      absl::StrCat(failed, " objects could not be tried, and are as before"));
}

absl::Status CollectGarbage(Store &store) {
  uint64_t failed = 0;
  uint64_t size = 0;
  auto report = [&](const Store::Spare &spare, const absl::Status &status) {
    Json line = {{"object", spare.id.Hex()},
                 {"needed", spare.is_needed},
                 {"size", spare.size}};
    if (status.ok()) {
      size += spare.size;
    } else {
      ++failed;
      line["error"] = bedrock::EscapeBytes(status.ToString());
    }
    return WriteLine(line);
  };
  bool deletes = absl::GetFlag(FLAGS_delete) && !absl::GetFlag(FLAGS_dry_run);
  if (deletes) {
    RETURN_IF_ERROR(store.Free(report));
  } else {
    ASSIGN_OR_RETURN(std::vector<Store::Spare> spares, store.FindSpare());
    for (const Store::Spare &spare : spares) {
      RETURN_IF_ERROR(report(spare, absl::OkStatus()));
    }
  }
  RETURN_IF_ERROR(WriteLine({{"deleted", deletes}, {"size", size}}));
  if (failed == 0) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat(
      failed, " objects keep their former forms, as the new ones failed"));
}

absl::Status ListRoots(Store &store) {
  ASSIGN_OR_RETURN(std::vector<Root> roots, store.Roots());
  for (const Root &root : roots) {
    RETURN_IF_ERROR(WriteLine({{"object", root.object.Hex()},
                               {"tree", root.is_manifest},
                               {"mode", NameOf(root.mode)}}));
  }
  return absl::OkStatus();
}

absl::Status ListFunctions(Store &store) {
  ASSIGN_OR_RETURN(auto uses, store.FunctionsInUse());
  for (const auto &[function, count] : uses) {
    const auto &[name, version] = function;
    RETURN_IF_ERROR(WriteLine({{"function", bedrock::EscapeBytes(name)},
                               {"version", version},
                               {"objects", count},
                               {"known", store.Knows(name, version)}}));
  }
  return absl::OkStatus();
}

absl::Status Undo(Store &store, std::string_view text) {
  ASSIGN_OR_RETURN(ObjectId id, ParseId(text));
  ASSIGN_OR_RETURN(std::optional<Former> former, store.FindFormer(id));
  if (!former.has_value()) {
    return absl::FailedPreconditionError(
        absl::StrCat("Object ", id.Hex(), " has no former form"));
  }
  if (!absl::GetFlag(FLAGS_dry_run)) RETURN_IF_ERROR(store.Undo(id));
  return WriteLine({{"object", id.Hex()}});
}

struct Command {
  std::string_view name;
  // For each argument. Null for those that take them together.
  absl::Status (*run)(Store &store, std::string_view argument);
  // For those that take none.
  absl::Status (*run_whole)(Store &store) = nullptr;
  bool takes_mode = false;
};
constexpr Command kCommands[] = {{"put", Put, nullptr, true},
                                 {"locate", Locate, nullptr, true},
                                 {"ingest", Ingest, nullptr, true},
                                 {"recompress", Recompress, nullptr, true},
                                 {"cat", Cat},
                                 {"explain", Explain},
                                 {"verify", nullptr},
                                 {"restore", Restore},
                                 {"materialize", nullptr},
                                 {"forget", Forget},
                                 {"gc", nullptr, CollectGarbage},
                                 {"upgrade", nullptr, nullptr, true},
                                 {"undo", Undo},
                                 {"roots", nullptr, ListRoots},
                                 {"functions", nullptr, ListFunctions},
                                 {"limits", nullptr, ShowLimits}};

int Fail(const absl::Status &status, int exit_status) {
  absl::FPrintF(stderr, "refold: %s\n", status.ToString());
  return exit_status;
}

int Finish(int result) {
  if (std::fflush(stdout) == 0) return result;
  return Fail(absl::UnavailableError("The output cannot be written"),
              kSomeFailed);
}

int Main(Arguments arguments) {
  std::string path = absl::GetFlag(FLAGS_store);
  if (path.empty()) {
    return Fail(absl::InvalidArgumentError("--store is not given"), kBadUsage);
  }
  const Command *command =
      arguments.empty()
          ? std::ranges::end(kCommands)
          : absl::c_find_if(kCommands, [&](const Command &candidate) {
              return candidate.name == std::string_view(arguments.front());
            });
  if (command == std::ranges::end(kCommands)) {
    return Fail(absl::InvalidArgumentError("no such command"), kBadUsage);
  }
  if (absl::StatusOr<std::optional<Mode>> mode = ModeAskedFor(); !mode.ok()) {
    return Fail(mode.status(), kBadUsage);
  } else if (mode->has_value() && !command->takes_mode) {
    return Fail(absl::InvalidArgumentError(
                    absl::StrCat(command->name, " takes no --mode")),
                kBadUsage);
  }
  if (AnyLimitIsGiven() && command->run_whole != ShowLimits) {
    return Fail(absl::InvalidArgumentError(
                    absl::StrCat(command->name, " takes no limits")),
                kBadUsage);
  }
  bool makes_store = (command->run == Put || command->run == Locate ||
                      command->run == Ingest || command->run == Recompress ||
                      AnyLimitIsGiven()) &&
                     !absl::GetFlag(FLAGS_dry_run);
  absl::StatusOr<std::unique_ptr<Store>> store = Store::Open(
      path, AllFunctions(path),
      makes_store ? Store::IfMissing::kMake : Store::IfMissing::kFail,
      kRefoldCommit);
  if (!store.ok()) return Fail(store.status(), kBadUsage);

  std::vector<std::string> objects(arguments.begin() + 1, arguments.end());
  if (command->run_whole != nullptr) {
    if (!objects.empty()) {
      return Fail(absl::InvalidArgumentError("it takes no arguments"),
                  kBadUsage);
    }
    absl::Status status = command->run_whole(**store);
    return status.ok() ? Finish(kAllDone) : Fail(status, kSomeFailed);
  }
  bool is_verify = command->name == "verify";
  bool is_upgrade = command->name == "upgrade";
  if (objects.empty() && !is_verify && !is_upgrade) {
    return Fail(absl::InvalidArgumentError("nothing is named"), kBadUsage);
  }
  if (command->run == nullptr) {
    if (!is_verify && !is_upgrade && objects.size() != 2) {
      return Fail(absl::InvalidArgumentError(
                      "materialize takes a manifest and a directory"),
                  kBadUsage);
    }
    absl::Status status = is_verify ? Verify(**store, objects)
                          : is_upgrade
                              ? UpgradeRoots(**store, objects)
                              : Materialize(**store, objects[0], objects[1]);
    if (!status.ok()) return Fail(status, kSomeFailed);
    objects.clear();
  }
  // One that fails does not keep the others from being done.
  int result = kAllDone;
  for (const std::string &object : objects) {
    absl::Status status = command->run(**store, object);
    if (!status.ok()) result = Fail(status, kSomeFailed);
  }
  return Finish(result);
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  absl::SetProgramUsageMessage(
      "keeps files in fewer bytes, each of which comes back\n"
      "usage: refold --store=DIR [--mode=normal|deep] put FILE...\n"
      "       refold --store=DIR [--mode=normal|deep] locate FILE...\n"
      "       refold --store=DIR [--archives=DIR,...] "
      "[--checkpoint_spacing=BYTES]\n"
      "              [--checkpoint_seconds=NUMBER] [--mode=normal|deep] "
      "ingest TREE...\n"
      "       refold --store=DIR materialize MANIFEST DIRECTORY\n"
      "       refold --store=DIR [--mode=normal|deep] recompress "
      "SHEET|FILE...\n"
      "       refold --store=DIR cat [--range=BEGIN-END] OBJECT...\n"
      "       refold --store=DIR explain OBJECT...\n"
      "       refold --store=DIR verify [OBJECT...]\n"
      "       refold --store=DIR restore OBJECT...\n"
      "       refold --store=DIR forget OBJECT...\n"
      "       refold --store=DIR gc [--delete]\n"
      "       refold --store=DIR upgrade [--dry_run|--apply] "
      "[--mode=normal|deep] [OBJECT...]\n"
      "       refold --store=DIR undo OBJECT...\n"
      "       refold --store=DIR roots\n"
      "       refold --store=DIR functions\n"
      "       refold --store=DIR [--open=TIME] [--play=TIME] [--cores=NUMBER] "
      "[--dry_run] limits");
  std::vector<char *> arguments = absl::ParseCommandLine(argc, argv);
  return refold::Main(std::span<char *const>(arguments).subspan(1));
}
