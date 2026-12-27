// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/contents.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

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
#include "refold/xz_blocks.h"

namespace refold {
namespace {

// A stretch of one of the contents, and the object that has it alone. Without
// one it is packed with the others.
struct Stretch {
  uint64_t offset = 0;
  uint64_t size = 0;
  std::optional<ObjectId> object;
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

bool IsSheet(std::string_view name) {
  return absl::EndsWithIgnoreCase(name, ".cue") ||
         absl::EndsWithIgnoreCase(name, ".gdi") ||
         absl::EndsWithIgnoreCase(name, ".ccd");
}

class ContentsPlanner {
 public:
  ContentsPlanner(ObjectPlan &plan, std::span<const Content> contents)
      : plan_(plan), contents_(contents), stretches_(contents.size()) {}

  // Finds the CD images, and makes them CHDs.
  absl::Status PlanDiscs();
  absl::Status PlanContainers(ContainerPlanner plan_container);
  // Packs what has no object yet, and joins it all.
  absl::StatusOr<ObjectId> Finish();

 private:
  // `directory` has the contents that lie in the one of the sheet.
  absl::Status PlanDisc(size_t sheet, std::span<const size_t> directory);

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
      // What is no disc, or a strange one, is packed as other files are.
      if (!absl::IsInvalidArgument(status) && !absl::IsUnimplemented(status) &&
          !absl::IsDataLoss(status) && !absl::IsOutOfRange(status)) {
        RETURN_IF_ERROR(status);
      }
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
  ASSIGN_OR_RETURN(DiscForms forms,
                   MakeDiscForms(
                       sheet_place, names,
                       [&](size_t place) -> absl::StatusOr<DiscFile> {
                         const Content &content = contents_[directory[place]];
                         ASSIGN_OR_RETURN(ObjectId id, IdOf(*content.bytes));
                         return DiscFile{.bytes = content.bytes, .id = id};
                       },
                       [&](auto write) { return plan_.MakeFile(write); }));

  // A second sheet of the same disc, such as the .cue beside a .ccd, has no
  // more use for its files.
  absl::erase_if(forms.files, [&](const auto &file) {
    return !stretches_[directory[file.first]].empty();
  });
  if (forms.files.empty()) return absl::OkStatus();
  std::optional<ObjectId> chd;
  std::optional<ObjectId> subchannel;
  if (forms.chd != nullptr) {
    ASSIGN_OR_RETURN(chd, plan_.Keep(forms.chd));
  }
  if (forms.subchannel != nullptr) {
    ASSIGN_OR_RETURN(subchannel, plan_.Keep(forms.subchannel));
  }
  for (const auto &[place, pieces] : forms.files) {
    size_t index = directory[place];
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

absl::StatusOr<ObjectId> ContentsPlanner::Finish() {
  struct Loose {
    size_t content;
    size_t stretch;
  };
  std::vector<Loose> loose;
  for (size_t i = 0; i < contents_.size(); ++i) {
    uint64_t size = contents_[i].bytes->size();
    if (stretches_[i].empty() && size != 0) {
      stretches_[i].push_back({.offset = 0, .size = size, .object = {}});
    }
    for (size_t j = 0; j < stretches_[i].size(); ++j) {
      if (!stretches_[i][j].object.has_value()) {
        loose.push_back({.content = i, .stretch = j});
      }
    }
  }
  // Files of one kind have the most in common.
  std::vector<std::string> extensions;
  for (const Content &content : contents_) {
    extensions.push_back(LowerExtension(content.name));
  }
  std::ranges::stable_sort(loose, {}, [&](const Loose &one) {
    const std::string &name = contents_[one.content].name;
    return std::tuple<std::string_view, std::string_view, std::string_view>(
        extensions[one.content], BaseName(name), name);
  });

  std::vector<std::shared_ptr<const Bytes>> parts;
  absl::flat_hash_map<std::pair<size_t, size_t>, uint64_t> places;
  uint64_t end = 0;
  for (const Loose &one : loose) {
    const Stretch &stretch = stretches_[one.content][one.stretch];
    ASSIGN_OR_RETURN(parts.emplace_back(), Slice(contents_[one.content].bytes,
                                                 stretch.offset, stretch.size));
    places[{one.content, one.stretch}] = end;
    end += stretch.size;
  }

  std::vector<ObjectId> inputs;
  if (end != 0) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> joined,
                     Join(std::move(parts)));
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                     plan_.MakeFile([&](const bedrock::FileDescriptor &out) {
                       return WriteXzBlocks(*joined, out).status();
                     }));
    ObjectId id;
    if (packed->size() < joined->size()) {
      ASSIGN_OR_RETURN(ObjectId packed_id, plan_.Keep(std::move(packed)));
      ASSIGN_OR_RETURN(id, plan_.Make({.function = UnxzFunction(),
                                       .parameters = "",
                                       .inputs = {packed_id}},
                                      std::move(joined)));
    } else {
      ASSIGN_OR_RETURN(id, plan_.Keep(std::move(joined)));
    }
    inputs.push_back(id);
  }

  absl::flat_hash_map<ObjectId, size_t> input_places;
  std::vector<GatheredPart> gathered;
  std::vector<std::shared_ptr<const Bytes>> whole;
  for (size_t i = 0; i < contents_.size(); ++i) {
    whole.push_back(contents_[i].bytes);
    for (size_t j = 0; j < stretches_[i].size(); ++j) {
      const Stretch &stretch = stretches_[i][j];
      GatheredPart part = {.input = 0, .offset = 0, .size = stretch.size};
      if (stretch.object.has_value()) {
        auto [place, is_new] =
            input_places.emplace(*stretch.object, inputs.size());
        if (is_new) inputs.push_back(*stretch.object);
        part.input = place->second;
      } else {
        part.offset = places.at({i, j});
      }
      gathered.push_back(part);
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

absl::StatusOr<ObjectId> PlanContents(ObjectPlan &plan,
                                      std::span<const Content> contents,
                                      ContainerPlanner plan_container) {
  ContentsPlanner planner(plan, contents);
  RETURN_IF_ERROR(planner.PlanDiscs());
  RETURN_IF_ERROR(planner.PlanContainers(plan_container));
  return planner.Finish();
}

}  // namespace refold
