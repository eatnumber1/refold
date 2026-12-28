// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/contents.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/adpcm_find.h"
#include "refold/adpcm_pack.h"
#include "refold/adx_find.h"
#include "refold/adx_model.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/disc_forms.h"
#include "refold/member_name.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/rar_archive.h"
#include "refold/store.h"
#include "refold/wave_file.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

// A stretch of one of the contents, and the object that has it, from `place`
// on. Without one it is still to be packed with the others.
struct Stretch {
  uint64_t offset = 0;
  uint64_t size = 0;
  std::optional<ObjectId> object;
  uint64_t place = 0;
};

// A file from this size on is an object of its own, so that a store has it once
// however many archives have it. Smaller ones pack better beside each other: on
// public archives, up to 22% better for files from 1 MiB on. Of what repeats in
// 12,013 rars of games, 94% was in files of this size.
constexpr uint64_t kOwnObjectBytes = uint64_t{1} << 22;

// npos + 1 is 0.
std::string_view BaseName(std::string_view name) {
  return name.substr(name.find_last_of("/\\") + 1);
}

std::string LowerExtension(std::string_view name) {
  std::string_view base = BaseName(name);
  size_t dot = base.rfind('.');
  if (dot == std::string_view::npos) return "";
  return absl::AsciiStrToLower(base.substr(dot + 1));
}

// Whether it is for what is no disc, or one that no CHD can have. That is
// packed as other files are.
bool IsOfStrangeDisc(const absl::Status &status) {
  return absl::IsInvalidArgument(status) || absl::IsUnimplemented(status) ||
         absl::IsDataLoss(status) || absl::IsOutOfRange(status);
}

class ContentsPlanner {
 public:
  ContentsPlanner(ObjectPlan &plan, std::span<const Content> contents)
      : plan_(plan), contents_(contents), stretches_(contents.size()) {}

  // Finds the CD images, and makes them CHDs.
  absl::Status PlanDiscs(ContainerPlanner plan_container);
  absl::Status PlanSound(ContainerPlanner plan_container);
  // Plans the volumes of each rar archive together.
  absl::Status PlanVolumes(ContainerPlanner plan_container);
  absl::Status PlanContainers(ContainerPlanner plan_container);
  // Finds sound that games have packed, wherever it is in the others.
  absl::Status PlanPackedSound();
  // Packs what has no object yet, and joins it all.
  absl::StatusOr<ObjectId> Finish();

 private:
  // Packs together what has no object yet, of those contents that are read
  // throughout, or of the others.
  absl::Status PackLoose(bool is_read_throughout);
  // What is still to be packed.
  struct Loose {
    Stretch *stretch;
    std::string_view name;
    std::shared_ptr<const Bytes> bytes;
  };
  static std::vector<std::vector<size_t>> GroupsOf(
      std::span<const Loose> loose);
  // Packs them to one object.
  static absl::Status PackTogether(ObjectPlan &plan,
                                   std::span<const Loose> loose);
  // Packs each of a group of large files to an object of its own, or, if that
  // takes over a hundredth more, all to one: some are nearly the same.
  absl::Status PackLarge(std::span<const Loose> files);
  // Has one of the contents made as an object of its own, which is planned.
  absl::Status SetWhole(size_t index);
  struct PlannedWave {
    size_t index = 0;
    ObjectPlan plan;
  };
  // Takes the plans of WAVE files, or packs a group of them together if the
  // plans take over a hundredth more: a record of sound does not see that
  // another file has nearly the same.
  absl::Status AddWaves(std::vector<PlannedWave> waves);
  // Sound that a game has packed, as ADX if it has a format, or as frames of
  // the PlayStation family.
  struct PackedSound {
    uint64_t offset = 0;
    uint64_t size = 0;
    std::optional<AdxFormat> adx;
    // The object that has it, from `place` on, once there is one.
    std::optional<ObjectId> object;
    uint64_t place = 0;
  };
  static absl::StatusOr<std::vector<PackedSound>> FindPackedSound(
      const Bytes &bytes);
  // Those sounds of one of the contents that are packed in one way.
  struct Sounding {
    size_t index = 0;
    std::vector<PackedSound *> sounds;
    uint64_t sound_bytes = 0;
  };
  // Sounds that are made from one record.
  struct RecordedSounds {
    explicit RecordedSounds(std::shared_ptr<Scratch> scratch)
        : plan(std::move(scratch)) {}

    ObjectPlan plan;
    ObjectId id;
    std::shared_ptr<const Bytes> frames;
    // Where in it each of them is.
    std::vector<std::pair<PackedSound *, uint64_t>> places;
  };
  absl::StatusOr<RecordedSounds> RecordSounds(
      const std::optional<AdxFormat> &adx, std::span<const Sounding> group);
  // All that are packed in one way.
  absl::Status PlanSoundsOf(const std::optional<AdxFormat> &adx,
                            std::span<const Sounding> all);
  // Whether the plan of some sounds is clearly smaller than what `frames`, all
  // of them, pack to. What looked like sound may be other data, and a record
  // does not see that another file has nearly the same.
  absl::StatusOr<bool> IsBetterThanPacking(const ObjectPlan &plan,
                                           std::shared_ptr<const Bytes> frames);
  void Take(RecordedSounds recorded);
  // `directory` has the contents that lie in the one of the sheet.
  absl::Status PlanDisc(size_t sheet, std::span<const size_t> directory,
                        ContainerPlanner plan_container);
  absl::Status PlanVolumeSet(std::vector<size_t> set,
                             ContainerPlanner plan_container);
  // Has one of the contents made from these pieces of its disc.
  absl::Status AddPieces(size_t index, std::span<const FormPiece> pieces,
                         const DiscObjects &objects);

  ObjectPlan &plan_;
  std::span<const Content> contents_;
  // Of each of the contents, once it has a better form.
  std::vector<std::vector<Stretch>> stretches_;
};

absl::Status ContentsPlanner::PlanDiscs(ContainerPlanner plan_container) {
  std::map<std::string_view, std::vector<size_t>> directories;
  for (size_t i = 0; i < contents_.size(); ++i) {
    std::string_view name = contents_[i].name;
    name.remove_suffix(BaseName(name).size());
    directories[name].push_back(i);
  }
  for (const auto &[name, directory] : directories) {
    for (size_t i : directory) {
      if (!IsSheet(contents_[i].name)) continue;
      absl::Status status = PlanDisc(i, directory, plan_container);
      if (!IsOfStrangeDisc(status)) RETURN_IF_ERROR(status);
    }
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanDisc(size_t sheet,
                                       std::span<const size_t> directory,
                                       ContainerPlanner plan_container) {
  std::vector<std::string> names;
  size_t sheet_place = 0;
  for (size_t place = 0; place < directory.size(); ++place) {
    if (directory[place] == sheet) sheet_place = place;
    names.emplace_back(BaseName(contents_[directory[place]].name));
  }
  ASSIGN_OR_RETURN(
      DiscForms forms,
      MakeDiscForms(
          sheet_place, names,
          [&](size_t place) -> absl::StatusOr<DiscFile> {
            const Content &content = contents_[directory[place]];
            ASSIGN_OR_RETURN(ObjectId id, IdOf(*content.bytes));
            return DiscFile{.bytes = content.bytes, .id = id};
          },
          [&](auto write) { return plan_.scratch()->MakeFile(write); }));

  // A second sheet of the same disc, such as the .cue beside a .ccd, has no
  // more use for its files.
  absl::erase_if(forms.files, [&](const auto &file) {
    return !stretches_[directory[file.first]].empty();
  });
  if (forms.files.empty()) return absl::OkStatus();
  DiscObjects objects;
  ASSIGN_OR_RETURN(
      std::optional<DiscImage> image,
      PlanDiscImage(
          forms,
          [&](size_t place) { return contents_[directory[place]].bytes; },
          plan_.scratch(), plan_container));
  if (image.has_value()) {
    objects.image = image->id;
    plan_.Add(std::move(image->plan));
  }
  auto is_used = [&](FormPiece::Source source) {
    return absl::c_any_of(forms.files, [&](const auto &file) {
      return absl::c_linear_search(
          std::views::transform(file.second, &FormPiece::source), source);
    });
  };
  if (forms.chd != nullptr && is_used(FormPiece::Source::kChd)) {
    ASSIGN_OR_RETURN(objects.chd, plan_.Keep(forms.chd));
  }
  if (forms.subchannel != nullptr && is_used(FormPiece::Source::kSubchannel)) {
    ASSIGN_OR_RETURN(objects.subchannel, plan_.Keep(forms.subchannel));
  }
  for (const auto &[place, pieces] : forms.files) {
    RETURN_IF_ERROR(AddPieces(directory[place], pieces, objects));
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::AddPieces(size_t index,
                                        std::span<const FormPiece> pieces,
                                        const DiscObjects &objects) {
  uint64_t offset = 0;
  for (const FormPiece &piece : pieces) {
    Stretch stretch = {.offset = offset, .size = piece.size, .object = {}};
    std::optional<Making> making = MakingOf(piece, objects);
    if (making.has_value()) {
      ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> original,
                       Slice(contents_[index].bytes, offset, piece.size));
      ASSIGN_OR_RETURN(stretch.object,
                       plan_.Make(*std::move(making), std::move(original)));
    }
    stretches_[index].push_back(stretch);
    offset += piece.size;
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanSound(ContainerPlanner plan_container) {
  for (size_t i = 0; i < contents_.size(); ++i) {
    if (contents_[i].sound_channels == 0 || contents_[i].bytes->size() == 0) {
      continue;
    }
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> sound,
                     plan_container(contents_.subspan(i, 1)));
    if (!sound.has_value()) continue;
    plan_.Add(*std::move(sound));
    RETURN_IF_ERROR(SetWhole(i));
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanVolumes(ContainerPlanner plan_container) {
  absl::flat_hash_map<uint64_t, size_t> places;
  std::vector<std::vector<size_t>> sets;
  for (size_t i = 0; i < contents_.size(); ++i) {
    uint64_t set = VolumeSet(contents_[i].name);
    if (set == 0 || !stretches_[i].empty()) continue;
    auto [place, is_new] = places.emplace(set, sets.size());
    if (is_new) sets.emplace_back();
    sets[place->second].push_back(i);
  }
  for (std::vector<size_t> &set : sets) {
    if (set.size() == 1) continue;
    RETURN_IF_ERROR(PlanVolumeSet(std::move(set), plan_container));
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanVolumeSet(std::vector<size_t> set,
                                            ContainerPlanner plan_container) {
  std::ranges::sort(set, {},
                    [&](size_t i) { return VolumeNameKey(contents_[i].name); });
  std::vector<const Bytes *> bytes;
  for (size_t i : set) bytes.push_back(contents_[i].bytes.get());
  absl::StatusOr<std::vector<size_t>> order = OrderOfRarVolumes(bytes);
  // With one that cannot be read, each is planned alone.
  if (IsOfUnreadableRar(order.status())) return absl::OkStatus();
  RETURN_IF_ERROR(order.status());
  std::vector<Content> volumes;
  for (size_t place : *order) volumes.push_back(contents_[set[place]]);
  ASSIGN_OR_RETURN(std::optional<ObjectPlan> inner, plan_container(volumes));
  if (!inner.has_value()) return absl::OkStatus();
  plan_.Add(*std::move(inner));
  for (size_t i : set) {
    ASSIGN_OR_RETURN(ObjectId id, IdOf(*contents_[i].bytes));
    stretches_[i].push_back(
        {.offset = 0, .size = contents_[i].bytes->size(), .object = id});
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanContainers(ContainerPlanner plan_container) {
  std::vector<PlannedWave> waves;
  for (size_t i = 0; i < contents_.size(); ++i) {
    uint64_t size = contents_[i].bytes->size();
    if (!stretches_[i].empty() || size == 0) continue;
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> inner,
                     plan_container(contents_.subspan(i, 1)));
    if (!inner.has_value() || !inner->IsBetterThan(size)) continue;
    ASSIGN_OR_RETURN(std::optional<WaveSamples> samples,
                     FindWaveSamples(*contents_[i].bytes));
    if (samples.has_value()) {
      waves.push_back({.index = i, .plan = *std::move(inner)});
      continue;
    }
    plan_.Add(*std::move(inner));
    RETURN_IF_ERROR(SetWhole(i));
  }
  return AddWaves(std::move(waves));
}

absl::Status ContentsPlanner::SetWhole(size_t index) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*contents_[index].bytes));
  stretches_[index] = {
      {.offset = 0, .size = contents_[index].bytes->size(), .object = id}};
  return absl::OkStatus();
}

absl::Status ContentsPlanner::AddWaves(std::vector<PlannedWave> waves) {
  std::vector<Packable> things;
  for (const PlannedWave &wave : waves) {
    const Content &content = contents_[wave.index];
    things.push_back({.name = content.name, .size = content.bytes->size()});
  }
  for (const std::vector<size_t> &group :
       PackingGroups(things, kXzBlockBytes)) {
    ObjectPlan apart(plan_.scratch());
    std::vector<Loose> files;
    for (size_t place : group) {
      PlannedWave &wave = waves[place];
      apart.Add(std::move(wave.plan));
      const Content &content = contents_[wave.index];
      stretches_[wave.index] = {
          {.offset = 0, .size = content.bytes->size(), .object = {}}};
      files.push_back({.stretch = &stretches_[wave.index][0],
                       .name = content.name,
                       .bytes = content.bytes});
    }
    if (group.size() > 1) {
      ObjectPlan together(plan_.scratch());
      RETURN_IF_ERROR(PackTogether(together, files));
      if (apart.stored_bytes() > together.stored_bytes() / 100 * 101) {
        plan_.Add(std::move(together));
        continue;
      }
    }
    plan_.Add(std::move(apart));
    for (size_t place : group) RETURN_IF_ERROR(SetWhole(waves[place].index));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<ContentsPlanner::PackedSound>>
ContentsPlanner::FindPackedSound(const Bytes &bytes) {
  std::vector<PackedSound> found;
  ASSIGN_OR_RETURN(std::vector<AdxSound> of_adx, FindAdx(bytes));
  for (const AdxSound &sound : of_adx) {
    found.push_back({.offset = sound.offset,
                     .size = sound.size,
                     .adx = sound.format,
                     .object = {}});
  }
  ASSIGN_OR_RETURN(std::vector<AdpcmSound> others, FindAdpcm(bytes));
  auto next = of_adx.begin();
  for (const AdpcmSound &sound : others) {
    // ADX has headers, so what is in it only looks like the other.
    while (next != of_adx.end() && next->offset + next->size <= sound.offset) {
      ++next;
    }
    if (next != of_adx.end() && next->offset < sound.offset + sound.size) {
      continue;
    }
    found.push_back(
        {.offset = sound.offset, .size = sound.size, .adx = {}, .object = {}});
  }
  std::ranges::sort(found, {}, &PackedSound::offset);
  return found;
}

absl::Status ContentsPlanner::PlanPackedSound() {
  // Of each of the contents.
  std::vector<std::vector<PackedSound>> found;
  found.resize(contents_.size());
  std::map<std::optional<AdxFormat>, std::vector<Sounding>> ways;
  for (size_t i = 0; i < contents_.size(); ++i) {
    if (!stretches_[i].empty() || contents_[i].is_read_throughout) continue;
    ASSIGN_OR_RETURN(found[i], FindPackedSound(*contents_[i].bytes));
    for (PackedSound &sound : found[i]) {
      std::vector<Sounding> &of_way = ways[sound.adx];
      if (of_way.empty() || of_way.back().index != i) {
        of_way.push_back({.index = i, .sounds = {}});
      }
      of_way.back().sounds.push_back(&sound);
      of_way.back().sound_bytes += sound.size;
    }
  }
  for (const auto &[adx, all] : ways) RETURN_IF_ERROR(PlanSoundsOf(adx, all));

  for (size_t i = 0; i < contents_.size(); ++i) {
    std::vector<Stretch> stretches;
    uint64_t end = 0;
    auto add_other = [&](uint64_t until) {
      if (end == until) return;
      stretches.push_back({.offset = end, .size = until - end, .object = {}});
      end = until;
    };
    for (const PackedSound &sound : found[i]) {
      if (!sound.object.has_value()) continue;
      add_other(sound.offset);
      if (!stretches.empty() && stretches.back().object == sound.object &&
          stretches.back().place + stretches.back().size == sound.place) {
        stretches.back().size += sound.size;
      } else {
        stretches.push_back({.offset = sound.offset,
                             .size = sound.size,
                             .object = sound.object,
                             .place = sound.place});
      }
      end += sound.size;
    }
    if (stretches.empty()) continue;
    add_other(contents_[i].bytes->size());
    stretches_[i] = std::move(stretches);
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanSoundsOf(const std::optional<AdxFormat> &adx,
                                           std::span<const Sounding> all) {
  std::vector<Sounding> small;
  std::vector<Sounding> large;
  for (const Sounding &one : all) {
    (one.sound_bytes >= kOwnObjectBytes ? large : small).push_back(one);
  }
  auto groups_of = [&](std::span<const Sounding> soundings) {
    std::vector<Packable> things;
    for (const Sounding &one : soundings) {
      things.push_back(
          {.name = contents_[one.index].name, .size = one.sound_bytes});
    }
    std::vector<std::vector<Sounding>> groups;
    for (const std::vector<size_t> &group :
         PackingGroups(things, kXzBlockBytes)) {
      std::vector<Sounding> &of_group = groups.emplace_back();
      for (size_t place : group) of_group.push_back(soundings[place]);
    }
    return groups;
  };
  for (const std::vector<Sounding> &group : groups_of(small)) {
    ASSIGN_OR_RETURN(RecordedSounds recorded, RecordSounds(adx, group));
    ASSIGN_OR_RETURN(bool is_better,
                     IsBetterThanPacking(recorded.plan, recorded.frames));
    if (is_better) Take(std::move(recorded));
  }
  // Each of these has a record of its own, so that a store has it once however
  // many archives have the file.
  for (const std::vector<Sounding> &group : groups_of(large)) {
    std::vector<RecordedSounds> better;
    for (const Sounding &one : group) {
      ASSIGN_OR_RETURN(RecordedSounds recorded,
                       RecordSounds(adx, std::span(&one, 1)));
      ASSIGN_OR_RETURN(bool is_better,
                       IsBetterThanPacking(recorded.plan, recorded.frames));
      if (is_better) better.push_back(std::move(recorded));
    }
    if (better.size() > 1) {
      ObjectPlan apart(plan_.scratch());
      std::vector<std::shared_ptr<const Bytes>> frames;
      for (const RecordedSounds &one : better) {
        apart.Add(one.plan);
        frames.push_back(one.frames);
      }
      ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> together,
                       Join(std::move(frames)));
      ASSIGN_OR_RETURN(bool is_better,
                       IsBetterThanPacking(apart, std::move(together)));
      if (!is_better) continue;
    }
    for (RecordedSounds &one : better) Take(std::move(one));
  }
  return absl::OkStatus();
}

absl::StatusOr<ContentsPlanner::RecordedSounds> ContentsPlanner::RecordSounds(
    const std::optional<AdxFormat> &adx, std::span<const Sounding> group) {
  // Games have the same sound in several places, and a record does not see it.
  // Whoever reads a repeat makes a chunk of the record for it, so short ones
  // are recorded again.
  constexpr uint64_t kLeastRepeat = uint64_t{1} << 16;
  RecordedSounds recorded(plan_.scratch());
  absl::flat_hash_map<ObjectId, uint64_t> places;
  std::vector<std::shared_ptr<const Bytes>> parts;
  uint64_t end = 0;
  for (const Sounding &sounding : group) {
    std::span<PackedSound *const> sounds = sounding.sounds;
    std::vector<std::shared_ptr<const Bytes>> slices;
    std::vector<ObjectId> ids;
    for (const PackedSound *sound : sounds) {
      ASSIGN_OR_RETURN(
          slices.emplace_back(),
          Slice(contents_[sounding.index].bytes, sound->offset, sound->size));
      ASSIGN_OR_RETURN(ids.emplace_back(), IdOf(*slices.back()));
    }
    for (size_t i = 0; i < sounds.size();) {
      // The sounds from here on that lie so in the record too.
      auto first = places.find(ids[i]);
      uint64_t repeated = 0;
      size_t next = i;
      while (first != places.end() && next < sounds.size() &&
             sounds[next]->offset == sounds[i]->offset + repeated) {
        auto place = places.find(ids[next]);
        if (place == places.end() ||
            place->second != first->second + repeated) {
          break;
        }
        repeated += sounds[next++]->size;
      }
      if (repeated >= kLeastRepeat) {
        uint64_t place = first->second;
        for (; i < next; ++i) {
          recorded.places.emplace_back(sounds[i], place);
          place += sounds[i]->size;
        }
        continue;
      }
      places.emplace(ids[i], end);
      recorded.places.emplace_back(sounds[i], end);
      end += sounds[i]->size;
      parts.push_back(std::move(slices[i]));
      ++i;
    }
  }

  ASSIGN_OR_RETURN(recorded.frames, Join(std::move(parts)));
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> record,
      plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &out) {
        if (!adx.has_value()) return WriteAdpcm({}, *recorded.frames, out);
        return WriteAdx({}, *adx, *recorded.frames, out);
      }));
  ASSIGN_OR_RETURN(ObjectId record_id, recorded.plan.Keep(std::move(record)));
  ASSIGN_OR_RETURN(
      recorded.id,
      recorded.plan.Make(
          {.function = adx.has_value() ? AdxFunction() : AdpcmFunction(),
           .parameters = "",
           .inputs = {record_id}},
          recorded.frames));
  return recorded;
}

absl::StatusOr<bool> ContentsPlanner::IsBetterThanPacking(
    const ObjectPlan &plan, std::shared_ptr<const Bytes> frames) {
  uint64_t size = frames->size();
  ObjectPlan packed(plan_.scratch());
  RETURN_IF_ERROR(packed.Pack(std::move(frames), std::span(&size, 1)).status());
  return plan.stored_bytes() <= packed.stored_bytes() / 100 * 98;
}

void ContentsPlanner::Take(RecordedSounds recorded) {
  plan_.Add(std::move(recorded.plan));
  for (auto &[sound, place] : recorded.places) {
    sound->object = recorded.id;
    sound->place = place;
  }
}

absl::Status ContentsPlanner::PackLoose(bool is_read_throughout) {
  std::vector<Loose> small;
  std::vector<Loose> large;
  for (size_t i = 0; i < contents_.size(); ++i) {
    if (contents_[i].is_read_throughout != is_read_throughout) continue;
    for (Stretch &stretch : stretches_[i]) {
      if (stretch.object.has_value()) continue;
      Loose loose = {
          .stretch = &stretch, .name = contents_[i].name, .bytes = nullptr};
      ASSIGN_OR_RETURN(loose.bytes,
                       Slice(contents_[i].bytes, stretch.offset, stretch.size));
      // What is read throughout is no file.
      bool is_large = !is_read_throughout && stretch.size >= kOwnObjectBytes;
      (is_large ? large : small).push_back(std::move(loose));
    }
  }
  RETURN_IF_ERROR(PackTogether(plan_, small));
  for (const std::vector<size_t> &group : GroupsOf(large)) {
    std::vector<Loose> files;
    for (size_t i : group) files.push_back(large[i]);
    RETURN_IF_ERROR(PackLarge(files));
  }
  return absl::OkStatus();
}

std::vector<std::vector<size_t>> ContentsPlanner::GroupsOf(
    std::span<const Loose> loose) {
  std::vector<Packable> things;
  for (const Loose &one : loose) {
    things.push_back({.name = one.name, .size = one.stretch->size});
  }
  return PackingGroups(things, kXzBlockBytes);
}

absl::Status ContentsPlanner::PackTogether(ObjectPlan &plan,
                                           std::span<const Loose> loose) {
  if (loose.empty()) return absl::OkStatus();
  std::vector<std::shared_ptr<const Bytes>> parts;
  std::vector<uint64_t> sizes;
  uint64_t end = 0;
  for (const std::vector<size_t> &group : GroupsOf(loose)) {
    uint64_t begin = end;
    for (size_t i : group) {
      loose[i].stretch->place = end;
      end += loose[i].stretch->size;
      parts.push_back(loose[i].bytes);
    }
    sizes.push_back(end - begin);
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> joined, Join(std::move(parts)));
  ASSIGN_OR_RETURN(ObjectId id, plan.Pack(std::move(joined), sizes));
  for (const Loose &one : loose) one.stretch->object = id;
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PackLarge(std::span<const Loose> files) {
  ObjectPlan apart(plan_.scratch());
  std::vector<ObjectId> ids;
  for (const Loose &file : files) {
    ASSIGN_OR_RETURN(ids.emplace_back(),
                     apart.Pack(file.bytes, std::span(&file.stretch->size, 1)));
  }
  if (files.size() > 1) {
    ObjectPlan together(plan_.scratch());
    RETURN_IF_ERROR(PackTogether(together, files));
    if (apart.stored_bytes() > together.stored_bytes() / 100 * 101) {
      plan_.Add(std::move(together));
      return absl::OkStatus();
    }
  }
  for (size_t i = 0; i < files.size(); ++i) {
    files[i].stretch->object = ids[i];
    files[i].stretch->place = 0;
    apart.NoteSharable(ids[i]);
  }
  plan_.Add(std::move(apart));
  return absl::OkStatus();
}

absl::StatusOr<ObjectId> ContentsPlanner::Finish() {
  for (size_t i = 0; i < contents_.size(); ++i) {
    uint64_t size = contents_[i].bytes->size();
    if (stretches_[i].empty() && size != 0) {
      stretches_[i].push_back({.offset = 0, .size = size, .object = {}});
    }
  }
  RETURN_IF_ERROR(PackLoose(/*is_read_throughout=*/false));
  RETURN_IF_ERROR(PackLoose(/*is_read_throughout=*/true));

  std::vector<ObjectId> inputs;
  absl::flat_hash_map<ObjectId, size_t> input_places;
  std::vector<GatheredPart> gathered;
  std::vector<std::shared_ptr<const Bytes>> whole;
  for (size_t i = 0; i < contents_.size(); ++i) {
    whole.push_back(contents_[i].bytes);
    for (const Stretch &stretch : stretches_[i]) {
      auto [place, is_new] =
          input_places.emplace(*stretch.object, inputs.size());
      if (is_new) inputs.push_back(*stretch.object);
      gathered.push_back({.input = place->second,
                          .offset = stretch.place,
                          .size = stretch.size});
    }
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> original,
                   Join(std::move(whole)));
  return plan_.Make({.function = ShortGatherFunction(),
                     .parameters = ShortGatherParameters(gathered),
                     .inputs = std::move(inputs)},
                    std::move(original));
}

}  // namespace

std::vector<std::vector<size_t>> PackingGroups(std::span<const Packable> things,
                                               uint64_t most_bytes) {
  std::vector<std::vector<size_t>> groups;
  uint64_t size = 0;
  for (size_t i = 0; i < things.size(); ++i) {
    if (groups.empty() || size > most_bytes ||
        things[i].size > most_bytes - size) {
      groups.emplace_back();
      size = 0;
    }
    groups.back().push_back(i);
    size += things[i].size;
  }
  for (std::vector<size_t> &group : groups) {
    // Files of one kind have the most in common.
    std::ranges::stable_sort(group, {}, [&](size_t i) {
      std::string_view name = things[i].name;
      return std::tuple(LowerExtension(name), BaseName(name), name);
    });
  }
  return groups;
}

bool IsSheet(std::string_view name) {
  return absl::EndsWithIgnoreCase(name, ".cue") ||
         absl::EndsWithIgnoreCase(name, ".gdi") ||
         absl::EndsWithIgnoreCase(name, ".ccd");
}

absl::StatusOr<std::optional<DiscImage>> PlanDiscImage(
    DiscForms &forms,
    absl::FunctionRef<std::shared_ptr<const Bytes>(size_t)> bytes_of,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_container) {
  if (forms.chd == nullptr) return std::nullopt;
  struct Part {
    FormPiece *piece;
    std::shared_ptr<const Bytes> bytes;
  };
  std::vector<Part> parts;
  for (auto &[file, pieces] : forms.files) {
    uint64_t offset = 0;
    for (FormPiece &piece : pieces) {
      if (piece.source == FormPiece::Source::kChd) {
        ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                         Slice(bytes_of(file), offset, piece.size));
        parts.push_back({.piece = &piece, .bytes = std::move(bytes)});
      }
      offset += piece.size;
    }
  }
  // Another sheet has them already.
  if (parts.empty()) return std::nullopt;
  // Two are at one place only if the first is empty.
  absl::c_sort(parts, [](const Part &a, const Part &b) {
    return std::pair(a.piece->offset, a.piece->size) <
           std::pair(b.piece->offset, b.piece->size);
  });
  std::vector<std::shared_ptr<const Bytes>> bytes;
  for (const Part &part : parts) bytes.push_back(part.bytes);
  // The image of one that has data too says itself where its sound is.
  Content content = {.name = "",
                     .bytes = nullptr,
                     .sound_channels = forms.is_all_sound ? 2U : 0U};
  ASSIGN_OR_RETURN(content.bytes, Join(std::move(bytes)));
  DiscImage image = {.plan = ObjectPlan(scratch), .id = {}};
  ASSIGN_OR_RETURN(image.id, PlanContents(image.plan, std::span(&content, 1),
                                          plan_container));
  if (image.plan.stored_bytes() >= forms.chd->size()) return std::nullopt;
  forms.chd = nullptr;
  uint64_t end = 0;
  for (const Part &part : parts) {
    part.piece->source = FormPiece::Source::kImage;
    part.piece->offset = end;
    end += part.piece->size;
  }
  return image;
}

absl::StatusOr<ObjectId> PlanContents(ObjectPlan &plan,
                                      std::span<const Content> contents,
                                      ContainerPlanner plan_container) {
  ContentsPlanner planner(plan, contents);
  RETURN_IF_ERROR(planner.PlanDiscs(plan_container));
  RETURN_IF_ERROR(planner.PlanSound(plan_container));
  RETURN_IF_ERROR(planner.PlanVolumes(plan_container));
  RETURN_IF_ERROR(planner.PlanContainers(plan_container));
  RETURN_IF_ERROR(planner.PlanPackedSound());
  return planner.Finish();
}

}  // namespace refold
