// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zip_plan.h"

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_functions.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/deflate_pack.h"
#include "refold/deflate_run.h"
#include "refold/file_bytes.h"
#include "refold/object_plan.h"
#include "refold/planner.h"
#include "refold/scratch.h"
#include "refold/zip_members.h"

namespace refold {
namespace {

constexpr uint16_t kStored = 0;
constexpr uint16_t kDeflate = 8;

// A stretch of the archive, and where its bytes come from.
struct Part {
  enum class Source : uint8_t { kPacked, kStored, kHeaders };
  Source source;
  uint64_t offset;
  uint64_t size;
};

// What a member unpacks to, in the file of all of them.
struct Unpacked {
  std::string name;
  uint64_t offset;
  uint64_t size;
};

class ZipPlanner {
 public:
  ZipPlanner(const std::shared_ptr<const Bytes> &zip,
             const std::shared_ptr<Scratch> &scratch,
             ContainerPlanner plan_inner, ZipFacts &facts)
      : zip_(zip), plan_inner_(plan_inner), facts_(facts), plan_(scratch) {}

  absl::StatusOr<std::optional<ObjectPlan>> Run();

 private:
  // Unpacks the members into `contents`, and writes what it takes to pack them
  // again into `record`.
  absl::Status Unpack(const bedrock::FileDescriptor &contents,
                      const bedrock::FileDescriptor &record);
  // Returns how many of the member's bytes can be made again.
  absl::StatusOr<uint64_t> UnpackMember(const FoundZipMember &member,
                                        const bedrock::FileDescriptor &contents,
                                        DeflatePackWriter &writer);
  void AddPart(Part::Source source, uint64_t offset, uint64_t size);
  absl::StatusOr<std::optional<ObjectPlan>> PlanInner(const Content &content);

  const std::shared_ptr<const Bytes> &zip_;
  ContainerPlanner plan_inner_;
  ZipFacts &facts_;
  ObjectPlan plan_;
  FoundZipMembers found_;
  // They cover the archive.
  std::vector<Part> parts_;
  // The names of the stored parts, in their order.
  std::vector<std::string> stored_names_;
  std::vector<Unpacked> unpacked_;
  uint64_t unpacked_end_ = 0;
  // All that is of no member, as one of the contents.
  std::shared_ptr<const Bytes> headers_;
};

absl::Status WriteAt(const bedrock::FileDescriptor &file, uint64_t offset,
                     std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, bytes.data(), bytes.size(),
                                               static_cast<off_t>(offset)));
    offset += count;
    bytes = bytes.subspan(count);
  }
  return absl::OkStatus();
}

void ZipPlanner::AddPart(Part::Source source, uint64_t offset, uint64_t size) {
  if (size == 0) return;
  parts_.push_back({.source = source, .offset = offset, .size = size});
}

absl::StatusOr<uint64_t> ZipPlanner::UnpackMember(
    const FoundZipMember &member, const bedrock::FileDescriptor &contents,
    DeflatePackWriter &writer) {
  // A record that is longer than this share of the packed bytes saves nothing:
  // what the member unpacks to has to be stored too.
  constexpr uint64_t kLeastSaving = 2;
  // Before so many bytes it is too early to say.
  constexpr uint64_t kTrialBytes = uint64_t{1} << 23;

  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                   Slice(zip_, member.offset, member.size));
  std::vector<DeflateRun> runs;
  uint64_t unpacked_size = 0;
  uint64_t packed_size = 0;
  uint64_t record_size = 0;
  bool is_unpredictable = false;
  bool is_too_long = false;
  absl::StatusOr<SplitStream> stream = SplitDeflate(
      *packed,
      [&](DeflateRun run, std::span<const uint8_t> bytes) -> absl::Status {
        is_too_long = !plan_.scratch()->TakeUnpacked(bytes.size());
        if (is_too_long) return absl::CancelledError();
        RETURN_IF_ERROR(
            WriteAt(contents, unpacked_end_ + unpacked_size, bytes));
        unpacked_size += run.unpacked_size;
        packed_size += run.packed_size;
        record_size += run.record.size();
        runs.push_back(std::move(run));
        is_unpredictable = packed_size >= kTrialBytes &&
                           record_size > packed_size / kLeastSaving;
        // Any error ends it.
        return is_unpredictable ? absl::CancelledError() : absl::OkStatus();
      });
  if (is_too_long) {
    ++facts_.too_long_members;
    return 0;
  }
  if (!is_unpredictable) {
    RETURN_IF_ERROR(stream.status());
    if (stream->unpacked_size == 0) {
      // Nothing, or an empty file.
      if (!stream->rest.ok()) ++facts_.damaged_members;
      return 0;
    }
    is_unpredictable = record_size > packed_size / kLeastSaving;
  }
  if (is_unpredictable) {
    // The next member is written over it.
    ++facts_.unpredictable_members;
    return 0;
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> so_far, BorrowFile(contents));
  RETURN_IF_ERROR(writer.Add(*packed, runs, *so_far, unpacked_end_));
  unpacked_.push_back(
      {.name = member.name, .offset = unpacked_end_, .size = unpacked_size});
  unpacked_end_ += unpacked_size;
  ++facts_.rebuilt_members;
  if (!stream->rest.ok()) ++facts_.cut_members;
  facts_.rebuilt_bytes += packed_size;
  facts_.record_bytes += record_size;
  return packed_size;
}

absl::Status ZipPlanner::Unpack(const bedrock::FileDescriptor &contents,
                                const bedrock::FileDescriptor &record) {
  DeflatePackWriter writer(record);
  uint64_t end = 0;
  for (const FoundZipMember &member : found_.members) {
    ++facts_.members;
    uint64_t taken = 0;
    Part::Source source = Part::Source::kPacked;
    if (member.is_encrypted ||
        (member.method != kStored && member.method != kDeflate)) {
      ++facts_.other_members;
      continue;
    }
    if (member.method == kStored) {
      ++facts_.stored_members;
      source = Part::Source::kStored;
      taken = member.size;
      if (taken != 0) stored_names_.push_back(member.name);
    } else {
      ASSIGN_OR_RETURN(taken, UnpackMember(member, contents, writer));
    }
    if (taken == 0) continue;
    AddPart(Part::Source::kHeaders, end, member.offset - end);
    AddPart(source, member.offset, taken);
    end = member.offset + taken;
  }
  AddPart(Part::Source::kHeaders, end, zip_->size() - end);
  // What an unpredictable member left there.
  RETURN_IF_ERROR(bedrock::syscalls::ftruncate(
      contents, static_cast<off_t>(unpacked_end_)));
  return writer.Finish().status();
}

absl::StatusOr<std::optional<ObjectPlan>> ZipPlanner::PlanInner(
    const Content &content) {
  // The headers begin as an archive does, and are none.
  if (content.bytes == headers_) return std::nullopt;
  return plan_inner_(content);
}

absl::StatusOr<std::optional<ObjectPlan>> ZipPlanner::Run() {
  absl::StatusOr<FoundZipMembers> found = FindZipMembers(*zip_);
  if (absl::IsInvalidArgument(found.status())) return std::nullopt;
  RETURN_IF_ERROR(found.status());
  found_ = *std::move(found);
  ++facts_.archives;
  if (!found_.has_directory) ++facts_.without_directory;

  std::shared_ptr<const Bytes> record;
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> unpacked,
      plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &contents) {
        absl::StatusOr<std::shared_ptr<const Bytes>> made =
            plan_.scratch()->MakeFile([&](const bedrock::FileDescriptor &out) {
              return Unpack(contents, out);
            });
        if (made.ok()) record = *std::move(made);
        return made.status();
      }));
  if (unpacked_.empty() && stored_names_.empty()) return std::nullopt;

  // The contents are what the members unpack to, in their order, then the
  // stored members, and then all that is of no member.
  std::vector<Content> contents;
  auto add = [&](std::string name, std::shared_ptr<const Bytes> bytes) {
    contents.push_back({.name = std::move(name), .bytes = std::move(bytes)});
  };
  for (Unpacked &one : unpacked_) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Slice(unpacked, one.offset, one.size));
    add(std::move(one.name), std::move(bytes));
  }
  uint64_t stored_end = unpacked_end_;
  std::vector<std::shared_ptr<const Bytes>> headers;
  std::vector<std::shared_ptr<const Bytes>> packed_parts;
  auto name = stored_names_.begin();
  for (const Part &part : parts_) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Slice(zip_, part.offset, part.size));
    switch (part.source) {
      case Part::Source::kPacked:
        packed_parts.push_back(std::move(bytes));
        break;
      case Part::Source::kStored:
        stored_end += part.size;
        add(std::move(*name), std::move(bytes));
        ++name;
        break;
      case Part::Source::kHeaders:
        headers.push_back(std::move(bytes));
        break;
    }
  }
  if (!headers.empty()) {
    ASSIGN_OR_RETURN(headers_, Join(std::move(headers)));
    // Their place in the archive is everywhere.
    contents.push_back(
        {.name = "", .bytes = headers_, .is_read_throughout = true});
  }
  ASSIGN_OR_RETURN(ObjectId contents_id,
                   PlanContents(plan_, contents, [&](const Content &content) {
                     return PlanInner(content);
                   }));

  std::vector<ObjectId> inputs = {contents_id};
  if (!packed_parts.empty()) {
    ASSIGN_OR_RETURN(ObjectId record_id, plan_.Keep(std::move(record)));
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                     Join(std::move(packed_parts)));
    ASSIGN_OR_RETURN(ObjectId packed_id,
                     plan_.Make({.function = DeflatePackFunction(),
                                 .parameters = "",
                                 .inputs = {contents_id, record_id}},
                                std::move(packed)));
    inputs.push_back(packed_id);
  }

  std::vector<GatheredPart> gathered;
  uint64_t packed_place = 0;
  uint64_t stored_place = unpacked_end_;
  uint64_t headers_place = stored_end;
  for (const Part &part : parts_) {
    bool is_packed = part.source == Part::Source::kPacked;
    uint64_t &place = is_packed                              ? packed_place
                      : part.source == Part::Source::kStored ? stored_place
                                                             : headers_place;
    gathered.push_back({.input = is_packed ? size_t{1} : size_t{0},
                        .offset = place,
                        .size = part.size});
    place += part.size;
  }
  RETURN_IF_ERROR(plan_
                      .Make({.function = ShortGatherFunction(),
                             .parameters = ShortGatherParameters(gathered),
                             .inputs = std::move(inputs)},
                            zip_)
                      .status());
  return std::move(plan_);
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanZip(
    const std::shared_ptr<const Bytes> &zip,
    const std::shared_ptr<Scratch> &scratch, ContainerPlanner plan_inner,
    ZipFacts &facts) {
  return ZipPlanner(zip, scratch, plan_inner, facts).Run();
}

}  // namespace refold
