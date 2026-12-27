// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar_plan.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/rar3_pack.h"
#include "refold/rar_archive.h"
#include "refold/scratch.h"

namespace refold {
namespace {

using BytesPointer = std::shared_ptr<const Bytes>;

// Where the bytes of a stretch of a volume come from.
enum class Source : uint8_t { kPacked, kStored, kHeaders };

class RarPlanner {
 public:
  RarPlanner(std::span<const BytesPointer> volumes,
             const std::shared_ptr<Scratch> &scratch,
             ContainerPlanner plan_inner, RarFacts &facts)
      : volumes_(volumes),
        plan_inner_(plan_inner),
        facts_(facts),
        plan_(scratch) {}

  absl::StatusOr<std::optional<ObjectPlan>> Run();

 private:
  // What kind of member it is, by what its header says.
  enum class Kind : uint8_t { kEmpty, kStored, kPacked, kOther };
  Kind KindOf(const RarMember &member) const;

  absl::StatusOr<BytesPointer> PartsOf(const RarMember &member) const;
  // Unpacks the members into `contents`, and writes what it takes to pack them
  // again into `record`.
  absl::Status Unpack(const bedrock::FileDescriptor &contents,
                      const bedrock::FileDescriptor &record);
  // Unpacks members that belong together.
  absl::Status UnpackRun(std::span<const RarMember * absl_nonnull const> run,
                         Rar3PackWriter &writer);
  void CountRefused(const absl::Status &why, uint64_t members);
  absl::StatusOr<std::optional<ObjectPlan>> PlanInner(const Content &content);

  std::span<const BytesPointer> volumes_;
  ContainerPlanner plan_inner_;
  RarFacts &facts_;
  ObjectPlan plan_;
  RarArchive archive_;
  // Each in the order of the archive.
  std::vector<const RarMember * absl_nonnull> rebuilt_;
  std::vector<const RarMember * absl_nonnull> stored_;
  // All that is of no member of these, as one of the contents.
  BytesPointer headers_;
};

RarPlanner::Kind RarPlanner::KindOf(const RarMember &member) const {
  constexpr int kRar4 = 4;
  constexpr int kVersion = 29;
  if (member.directory || member.packed_size == 0) return Kind::kEmpty;
  if (member.encrypted) return Kind::kOther;
  // One of no bytes that is packed to some has them for those behind it.
  // What is there of it is as good as a whole one.
  if (member.method == 0) return Kind::kStored;
  bool is_packed = archive_.format == kRar4 && member.version == kVersion &&
                   !member.unknown_size && !member.split_before &&
                   !member.split_after;
  return is_packed ? Kind::kPacked : Kind::kOther;
}

absl::StatusOr<BytesPointer> RarPlanner::PartsOf(
    const RarMember &member) const {
  std::vector<BytesPointer> parts;
  for (const RarMember::Part &part : member.parts) {
    ASSIGN_OR_RETURN(parts.emplace_back(),
                     Slice(volumes_[part.volume], part.offset, part.size));
  }
  return Join(std::move(parts));
}

void RarPlanner::CountRefused(const absl::Status &why, uint64_t members) {
  uint64_t &count = absl::IsResourceExhausted(why) ? facts_.too_long_members
                    : absl::IsUnimplemented(why) ? facts_.unpredictable_members
                                                 : facts_.damaged_members;
  count += members;
}

absl::Status RarPlanner::UnpackRun(
    std::span<const RarMember * absl_nonnull const> run,
    Rar3PackWriter &writer) {
  if (run.empty()) return absl::OkStatus();
  std::vector<Rar3PackedFile> files;
  for (const RarMember *member : run) {
    ASSIGN_OR_RETURN(BytesPointer packed, PartsOf(*member));
    files.push_back({.packed = std::move(packed),
                     .size = member->unpacked_size,
                     .solid = member->solid});
  }
  ASSIGN_OR_RETURN(Rar3PackWriter::Added added,
                   writer.Add(files, [this](uint64_t bytes) {
                     return plan_.scratch()->TakeUnpacked(bytes);
                   }));
  for (const RarMember *member : run.first(added.files)) {
    rebuilt_.push_back(member);
    facts_.rebuilt_bytes += member->packed_size;
  }
  facts_.rebuilt_members += added.files;
  CountRefused(added.why, run.size() - added.files);
  return absl::OkStatus();
}

absl::Status RarPlanner::Unpack(const bedrock::FileDescriptor &contents,
                                const bedrock::FileDescriptor &record) {
  Rar3PackWriter writer(contents, record);
  std::vector<const RarMember * absl_nonnull> run;
  // Whether a solid member has all those before it that it needs.
  bool can_go_on = false;
  for (const RarMember &member : archive_.members) {
    Kind kind = KindOf(member);
    if (kind == Kind::kEmpty) continue;
    ++facts_.members;
    if (kind == Kind::kStored) {
      ++facts_.stored_members;
      stored_.push_back(&member);
      continue;
    }
    if (!member.solid) {
      RETURN_IF_ERROR(UnpackRun(run, writer));
      run.clear();
      can_go_on = true;
    }
    can_go_on = can_go_on && kind == Kind::kPacked;
    if (can_go_on) {
      run.push_back(&member);
    } else {
      ++facts_.other_members;
    }
  }
  RETURN_IF_ERROR(UnpackRun(run, writer));
  ASSIGN_OR_RETURN(uint64_t record_size, writer.Finish());
  if (!rebuilt_.empty()) facts_.record_bytes += record_size;
  return absl::OkStatus();
}

absl::StatusOr<std::optional<ObjectPlan>> RarPlanner::PlanInner(
    const Content &content) {
  // The headers begin as an archive does, and are none.
  if (content.bytes == headers_) return std::nullopt;
  return plan_inner_(content);
}

absl::StatusOr<std::optional<ObjectPlan>> RarPlanner::Run() {
  std::vector<const Bytes * absl_nonnull> volumes;
  for (const BytesPointer &volume : volumes_) volumes.push_back(volume.get());
  absl::StatusOr<RarArchive> archive = ReadRarArchive(volumes);
  if (absl::IsInvalidArgument(archive.status())) return std::nullopt;
  ++facts_.archives;
  if (absl::IsDataLoss(archive.status()) ||
      absl::IsPermissionDenied(archive.status()) ||
      absl::IsUnimplemented(archive.status())) {
    ++facts_.unreadable_archives;
    return std::nullopt;
  }
  RETURN_IF_ERROR(archive.status());
  archive_ = *std::move(archive);

  BytesPointer record;
  ASSIGN_OR_RETURN(
      BytesPointer unpacked,
      plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &contents) {
        absl::StatusOr<BytesPointer> made =
            plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &out) {
              return Unpack(contents, out);
            });
        if (made.ok()) record = *std::move(made);
        return made.status();
      }));
  if (rebuilt_.empty() && stored_.empty()) return std::nullopt;

  // The contents are what the members unpack to, in their order, then the
  // stored members, and then all that is of neither.
  std::vector<Content> contents;
  std::vector<BytesPointer> packed_members;
  uint64_t unpacked_end = 0;
  for (const RarMember *member : rebuilt_) {
    ASSIGN_OR_RETURN(BytesPointer bytes,
                     Slice(unpacked, unpacked_end, member->unpacked_size));
    contents.push_back({.name = member->name, .bytes = std::move(bytes)});
    unpacked_end += member->unpacked_size;
    ASSIGN_OR_RETURN(packed_members.emplace_back(), PartsOf(*member));
  }
  uint64_t stored_end = unpacked_end;
  for (const RarMember *member : stored_) {
    ASSIGN_OR_RETURN(BytesPointer bytes, PartsOf(*member));
    stored_end += bytes->size();
    contents.push_back({.name = member->name, .bytes = std::move(bytes)});
  }

  // Each volume is gathered from the contents, the packed members and the
  // headers. Of each of them its stretches take the next bytes.
  struct Stretch {
    Source source = Source::kHeaders;
    uint64_t offset = 0;
    uint64_t size = 0;
  };
  std::vector<std::vector<Stretch>> stretches(volumes_.size());
  std::vector<uint64_t> ends(volumes_.size());
  auto add_headers = [&](size_t volume, uint64_t end) {
    uint64_t size = end - ends[volume];
    if (size == 0) return;
    stretches[volume].push_back({.offset = ends[volume], .size = size});
  };
  auto next_rebuilt = rebuilt_.begin();
  auto next_stored = stored_.begin();
  for (const RarMember &member : archive_.members) {
    Source source = Source::kHeaders;
    if (next_rebuilt != rebuilt_.end() && *next_rebuilt == &member) {
      source = Source::kPacked;
      ++next_rebuilt;
    } else if (next_stored != stored_.end() && *next_stored == &member) {
      source = Source::kStored;
      ++next_stored;
    } else {
      continue;
    }
    for (const RarMember::Part &part : member.parts) {
      if (part.size == 0) continue;
      add_headers(part.volume, part.offset);
      stretches[part.volume].push_back(
          {.source = source, .offset = part.offset, .size = part.size});
      ends[part.volume] = part.offset + part.size;
    }
  }
  std::vector<BytesPointer> headers;
  for (size_t i = 0; i < volumes_.size(); ++i) {
    add_headers(i, volumes_[i]->size());
    for (const Stretch &stretch : stretches[i]) {
      if (stretch.source != Source::kHeaders) continue;
      ASSIGN_OR_RETURN(headers.emplace_back(),
                       Slice(volumes_[i], stretch.offset, stretch.size));
    }
  }
  // There are some, as each volume begins with one.
  ASSIGN_OR_RETURN(headers_, Join(std::move(headers)));
  contents.push_back(
      {.name = "", .bytes = headers_, .is_read_throughout = true});

  ASSIGN_OR_RETURN(ObjectId contents_id,
                   PlanContents(plan_, contents, [&](const Content &content) {
                     return PlanInner(content);
                   }));
  std::vector<ObjectId> inputs = {contents_id};
  if (!rebuilt_.empty()) {
    ASSIGN_OR_RETURN(BytesPointer packed, Join(std::move(packed_members)));
    // The rest of what there is to look at is for ObjectPlan.
    RETURN_IF_ERROR(CheckRar3Pack(unpacked, record, *packed));
    ASSIGN_OR_RETURN(ObjectId record_id, plan_.Keep(std::move(record)));
    ASSIGN_OR_RETURN(ObjectId packed_id,
                     plan_.Make({.function = Rar4PackFunction(),
                                 .parameters = "",
                                 .inputs = {contents_id, record_id}},
                                std::move(packed)));
    inputs.push_back(packed_id);
  }

  // By source.
  std::array<uint64_t, 3> places = {0, unpacked_end, stored_end};
  for (size_t i = 0; i < volumes_.size(); ++i) {
    std::vector<GatheredPart> parts;
    for (const Stretch &stretch : stretches[i]) {
      uint64_t &place = places.at(static_cast<size_t>(stretch.source));
      bool is_packed = stretch.source == Source::kPacked;
      parts.push_back({.input = is_packed ? size_t{1} : size_t{0},
                       .offset = place,
                       .size = stretch.size});
      place += stretch.size;
    }
    RETURN_IF_ERROR(plan_
                        .Make({.function = ShortGatherFunction(),
                               .parameters = ShortGatherParameters(parts),
                               .inputs = inputs},
                              volumes_[i])
                        .status());
  }
  return std::move(plan_);
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanRar(
    std::span<const std::shared_ptr<const Bytes>> volumes,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    RarFacts &facts) {
  return RarPlanner(volumes, scratch, plan_inner, facts).Run();
}

}  // namespace refold
