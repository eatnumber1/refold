// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/contents.h"

#include <algorithm>
#include <array>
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
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/disc_forms.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/store.h"
#include "refold/text_bytes.h"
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
  absl::Status PlanDiscs();
  // Makes the sound of CDs a CHD of one track, or packs it if that is smaller.
  absl::Status PlanAudio();
  absl::Status PlanContainers(ContainerPlanner plan_container);
  // Packs what has no object yet, and joins it all.
  absl::StatusOr<ObjectId> Finish();

 private:
  // Packs together what has no object yet, of those contents that are read
  // throughout, or of the others.
  absl::Status PackLoose(bool is_read_throughout);
  // `directory` has the contents that lie in the one of the sheet.
  absl::Status PlanDisc(size_t sheet, std::span<const size_t> directory);
  // Has one of the contents made from these pieces of its disc.
  absl::Status AddPieces(size_t index, std::span<const FormPiece> pieces,
                         const std::optional<ObjectId> &chd,
                         const std::optional<ObjectId> &subchannel);

  ObjectPlan &plan_;
  std::span<const Content> contents_;
  // Of each of the contents, once it has a better form.
  std::vector<std::vector<Stretch>> stretches_;
};

absl::Status ContentsPlanner::PlanDiscs() {
  std::map<std::string_view, std::vector<size_t>> directories;
  for (size_t i = 0; i < contents_.size(); ++i) {
    std::string_view name = contents_[i].name;
    name.remove_suffix(BaseName(name).size());
    directories[name].push_back(i);
  }
  for (const auto &[name, directory] : directories) {
    for (size_t i : directory) {
      if (!IsSheet(contents_[i].name)) continue;
      absl::Status status = PlanDisc(i, directory);
      if (!IsOfStrangeDisc(status)) RETURN_IF_ERROR(status);
    }
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanDisc(size_t sheet,
                                       std::span<const size_t> directory) {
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
  std::optional<ObjectId> chd;
  std::optional<ObjectId> subchannel;
  auto is_used = [&](FormPiece::Source source) {
    return absl::c_any_of(forms.files, [&](const auto &file) {
      return absl::c_linear_search(
          std::views::transform(file.second, &FormPiece::source), source);
    });
  };
  if (forms.chd != nullptr && is_used(FormPiece::Source::kChd)) {
    ASSIGN_OR_RETURN(chd, plan_.Keep(forms.chd));
  }
  if (forms.subchannel != nullptr && is_used(FormPiece::Source::kSubchannel)) {
    ASSIGN_OR_RETURN(subchannel, plan_.Keep(forms.subchannel));
  }
  for (const auto &[place, pieces] : forms.files) {
    RETURN_IF_ERROR(AddPieces(directory[place], pieces, chd, subchannel));
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::AddPieces(
    size_t index, std::span<const FormPiece> pieces,
    const std::optional<ObjectId> &chd,
    const std::optional<ObjectId> &subchannel) {
  uint64_t offset = 0;
  for (const FormPiece &piece : pieces) {
    Stretch stretch = {.offset = offset, .size = piece.size, .object = {}};
    std::optional<Making> making = MakingOf(piece, chd, subchannel);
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

absl::Status ContentsPlanner::PlanAudio() {
  const std::string kNames[] = {"audio.cue", "audio.bin"};
  auto sheet = std::make_shared<TextBytes>(
      "FILE \"audio.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n");
  for (size_t i = 0; i < contents_.size(); ++i) {
    if (!contents_[i].is_cd_audio || contents_[i].bytes->size() == 0) continue;
    absl::StatusOr<DiscForms> forms = MakeDiscForms(
        0, kNames,
        [&](size_t place) -> absl::StatusOr<DiscFile> {
          std::shared_ptr<const Bytes> bytes = contents_[i].bytes;
          if (place == 0) bytes = sheet;
          ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
          return DiscFile{.bytes = std::move(bytes), .id = id};
        },
        [&](auto write) { return plan_.scratch()->MakeFile(write); });
    // Only of sound that is longer than any CHD, which no test has: 39 GB.
    if (IsOfStrangeDisc(forms.status())) continue;
    RETURN_IF_ERROR(forms.status());
    // Null for noise.
    if (forms->chd == nullptr) continue;
    // The music of old games repeats itself, which FLAC does not see.
    ObjectPlan packed(plan_.scratch());
    std::array groups = {contents_[i].bytes->size()};
    ASSIGN_OR_RETURN(ObjectId id, packed.Pack(contents_[i].bytes, groups));
    if (packed.stored_bytes() < forms->chd->size()) {
      plan_.Add(std::move(packed));
      stretches_[i].push_back({.offset = 0, .size = groups[0], .object = id});
      continue;
    }
    ASSIGN_OR_RETURN(ObjectId chd, plan_.Keep(forms->chd));
    RETURN_IF_ERROR(AddPieces(i, forms->files.at(1), chd, std::nullopt));
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PlanContainers(ContainerPlanner plan_container) {
  for (size_t i = 0; i < contents_.size(); ++i) {
    uint64_t size = contents_[i].bytes->size();
    if (!stretches_[i].empty() || size == 0) continue;
    ASSIGN_OR_RETURN(std::optional<ObjectPlan> inner,
                     plan_container(contents_[i]));
    if (!inner.has_value() || inner->stored_bytes() >= size) continue;
    plan_.Add(*std::move(inner));
    ASSIGN_OR_RETURN(ObjectId id, IdOf(*contents_[i].bytes));
    stretches_[i].push_back({.offset = 0, .size = size, .object = id});
  }
  return absl::OkStatus();
}

absl::Status ContentsPlanner::PackLoose(bool is_read_throughout) {
  std::vector<Stretch *> loose;
  std::vector<std::shared_ptr<const Bytes>> bytes;
  std::vector<Packable> things;
  for (size_t i = 0; i < contents_.size(); ++i) {
    if (contents_[i].is_read_throughout != is_read_throughout) continue;
    for (Stretch &stretch : stretches_[i]) {
      if (stretch.object.has_value()) continue;
      loose.push_back(&stretch);
      things.push_back({.name = contents_[i].name, .size = stretch.size});
      ASSIGN_OR_RETURN(bytes.emplace_back(),
                       Slice(contents_[i].bytes, stretch.offset, stretch.size));
    }
  }
  if (loose.empty()) return absl::OkStatus();

  std::vector<std::shared_ptr<const Bytes>> parts;
  std::vector<uint64_t> sizes;
  uint64_t end = 0;
  for (const std::vector<size_t> &group :
       PackingGroups(things, kXzBlockBytes)) {
    uint64_t begin = end;
    for (size_t i : group) {
      loose[i]->place = end;
      end += loose[i]->size;
      parts.push_back(bytes[i]);
    }
    sizes.push_back(end - begin);
  }
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> joined, Join(std::move(parts)));
  ASSIGN_OR_RETURN(ObjectId id, plan_.Pack(std::move(joined), sizes));
  for (Stretch *stretch : loose) stretch->object = id;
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

absl::StatusOr<ObjectId> PlanContents(ObjectPlan &plan,
                                      std::span<const Content> contents,
                                      ContainerPlanner plan_container) {
  ContentsPlanner planner(plan, contents);
  RETURN_IF_ERROR(planner.PlanDiscs());
  RETURN_IF_ERROR(planner.PlanAudio());
  RETURN_IF_ERROR(planner.PlanContainers(plan_container));
  return planner.Finish();
}

}  // namespace refold
