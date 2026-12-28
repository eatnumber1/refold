// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_forms.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/disc_functions.h"
#include "refold/disc_set.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/subchannel_codec.h"

namespace refold {
namespace {

// Far more than the sheet of any disc has.
constexpr uint64_t kMaxSheetBytes = uint64_t{1} << 20;

// Opens each file once.
class Files {
 public:
  explicit Files(absl::FunctionRef<absl::StatusOr<DiscFile>(size_t)> open)
      : open_(open) {}

  absl::StatusOr<const DiscFile *absl_nonnull> Open(size_t name) {
    auto file = files_.find(name);
    if (file == files_.end()) {
      ASSIGN_OR_RETURN(DiscFile opened, open_(name));
      file = files_.emplace(name, std::make_unique<DiscFile>(std::move(opened)))
                 .first;
    }
    return file->second.get();
  }

 private:
  absl::FunctionRef<absl::StatusOr<DiscFile>(size_t)> open_;
  absl::flat_hash_map<size_t, std::unique_ptr<DiscFile>> files_;
};

}  // namespace

absl::StatusOr<DiscForms> MakeDiscForms(
    size_t sheet, std::span<const std::string> names,
    absl::FunctionRef<absl::StatusOr<DiscFile>(size_t)> open,
    Scratch &scratch) {
  Files files(open);
  ASSIGN_OR_RETURN(const DiscFile *absl_nonnull text_file, files.Open(sheet));
  if (text_file->bytes->size() > kMaxSheetBytes) {
    return absl::InvalidArgumentError("far longer than the sheet of a disc");
  }
  std::vector<uint8_t> text(text_file->bytes->size());
  RETURN_IF_ERROR(text_file->bytes->ReadAt(0, text));
  ASSIGN_OR_RETURN(
      DiscSheet disc,
      ParseDiscSheet(names[sheet], std::string(text.begin(), text.end())));

  DiscForms forms;
  auto find = [&](std::optional<size_t> place, const std::string &wanted)
      -> absl::StatusOr<const DiscFile *absl_nullable> {
    if (place.has_value()) return files.Open(*place);
    if (!absl::c_linear_search(forms.missing, wanted)) {
      forms.missing.push_back(wanted);
    }
    return nullptr;
  };
  ASSIGN_OR_RETURN(std::vector<std::optional<size_t>> places,
                   FindDiscFiles(disc.sheet, names));
  std::vector<std::optional<size_t>> others =
      FindOtherForms(disc.sheet, places, names);
  std::vector<const DiscFile *absl_nullable> found;
  std::vector<const Bytes *absl_nullable> image_files;
  for (size_t i = 0; i < places.size(); ++i) {
    const std::string &wanted = disc.sheet.files[i].name;
    if (std::optional<size_t> other = others[i]) {
      forms.named_as[*other] = wanted;
      places[i] = other;
    }
    ASSIGN_OR_RETURN(found.emplace_back(), find(places[i], wanted));
    image_files.push_back(found.back() == nullptr ? nullptr
                                                  : found.back()->bytes);
  }
  std::optional<size_t> subchannel_place;
  const DiscFile *absl_nullable subchannel = nullptr;
  if (disc.subchannel_name.has_value()) {
    ASSIGN_OR_RETURN(subchannel_place,
                     FindDiscFile(*disc.subchannel_name, names));
    ASSIGN_OR_RETURN(subchannel, find(subchannel_place, *disc.subchannel_name));
  }

  ASSIGN_OR_RETURN(DiscPlan plan, PlanDisc(disc.sheet, image_files));
  ASSIGN_OR_RETURN(const Bytes *chd,
                   scratch.MakeFile([&](const bedrock::FileDescriptor &out) {
                     return WriteDisc(plan, image_files, out).status();
                   }));
  // What the CHD is in place of: the same bytes would be stored only once.
  uint64_t replaced_bytes = 0;
  absl::flat_hash_set<ObjectId> replaced = {text_file->id};
  for (size_t i = 0; i < found.size(); ++i) {
    if (found[i] == nullptr || !replaced.insert(found[i]->id).second) continue;
    for (const DiscPiece &piece : plan.files[i]) {
      if (piece.in_chd) replaced_bytes += piece.size;
    }
  }
  if (chd->size() < replaced_bytes) {
    forms.chd = chd;
    forms.is_all_sound =
        absl::c_all_of(disc.sheet.tracks, [](const auto &track) {
          return track.type == CdSheet::TrackType::kAudio;
        });
    for (size_t i = 0; i < found.size(); ++i) {
      std::optional<size_t> place = places[i];
      if (!place.has_value() || place == sheet) continue;
      std::vector<FormPiece> pieces;
      for (const DiscPiece &piece : plan.files[i]) {
        pieces.push_back({.size = piece.size,
                          .source = piece.in_chd ? FormPiece::Source::kChd
                                                 : FormPiece::Source::kFile,
                          .offset = piece.offset});
      }
      forms.files[*place] = std::move(pieces);
    }
  }

  if (subchannel != nullptr && subchannel_place.has_value() &&
      !forms.files.contains(*subchannel_place) && subchannel_place != sheet) {
    ASSIGN_OR_RETURN(const Bytes *packed,
                     scratch.MakeFile([&](const bedrock::FileDescriptor &out) {
                       BytesSource source(*subchannel->bytes);
                       return WriteSubchannel(source, subchannel->bytes->size(),
                                              out)
                           .status();
                     }));
    if (packed->size() < subchannel->bytes->size()) {
      forms.subchannel = packed;
      // It is not set again after the check above.
      // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
      forms.files[*subchannel_place] = {
          {.size = subchannel->bytes->size(),
           .source = FormPiece::Source::kSubchannel}};
    }
  }
  return forms;
}

std::optional<Making> MakingOf(const FormPiece &piece,
                               const DiscObjects &objects, Scratch &scratch) {
  switch (piece.source) {
    case FormPiece::Source::kFile:
      return std::nullopt;
    case FormPiece::Source::kChd:
      return Making{.function = scratch.Keep(ChdImageFunction()),
                    .parameters = ChdImageParameters(piece.offset, piece.size),
                    // Kept before any piece of it is made.
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                    .inputs = {objects.chd.value()}};
    case FormPiece::Source::kSubchannel:
      return Making{.function = scratch.Keep(SubchannelFunction()),
                    .parameters = "",
                    // Kept before any piece of it is made.
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                    .inputs = {objects.subchannel.value()}};
    case FormPiece::Source::kImage:
      return Making{.function = scratch.Keep(SliceFunction()),
                    .parameters = SliceParameters(piece.offset, piece.size),
                    // Kept before any piece of it is made.
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                    .inputs = {objects.image.value()}};
  }
}

}  // namespace refold
