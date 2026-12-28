// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_index.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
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
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/checkpoints.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/file_bytes.h"
#include "refold/hash.h"
#include "refold/member_name.h"
#include "refold/opened_objects.h"
#include "refold/rar5_decoder.h"
#include "refold/rar_archive.h"
#include "refold/scratch.h"
#include "refold/sdk.h"
#include "refold/store.h"
#include "refold/xz_blocks.h"
#include "refold/zip_archive.h"

namespace refold {
namespace {

// An archive can be made that has another one in it without end.
constexpr int kMostDepth = 16;

struct Digest {
  ObjectId id;
  uint32_t crc32 = 0;
};
absl::StatusOr<Digest> DigestOf(const Bytes &bytes) {
  Blake3 hash;
  Crc32 crc32;
  RETURN_IF_ERROR(ForEachBlock(
      bytes, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        hash.Update(data);
        crc32.Update(data);
        return absl::OkStatus();
      }));
  return Digest{.id = {.hash = hash.Digest()}, .crc32 = crc32.value()};
}

enum class Format : uint8_t { kNone, k7z, kZip, kRar };

absl::StatusOr<Format> FormatOf(const Bytes &bytes) {
  using namespace std::string_view_literals;
  std::array<uint8_t, 6> front{};
  size_t size =
      static_cast<size_t>(std::min<uint64_t>(front.size(), bytes.size()));
  RETURN_IF_ERROR(bytes.ReadAt(0, std::span(front).first(size)));
  std::string start(size, '\0');
  std::ranges::copy(std::span(front).first(size), start.begin());
  if (start == "7z\xBC\xAF\x27\x1C"sv) return Format::k7z;
  if (absl::StartsWith(start, "PK\3\4"sv)) return Format::kZip;
  if (start == "Rar!\x1A\7"sv) return Format::kRar;
  return Format::kNone;
}

// Whether the members lie in the archive as they are.
bool IsStored(const Block &block) {
  // A header may name a coder without an input.
  return block.coders.size() == 1 && block.inputs.size() == 1 &&
         block.coders[0].method == Method::kCopy &&
         block.inputs[0].size == block.unpacked_size();
}

// Of those that are unpacked together, far more than any disk has.
constexpr uint64_t kMostUnpacked = uint64_t{1} << 62;

std::u16string UnitsOf(std::string_view name) {
  std::span<const uint8_t> units = bedrock::BlobOf(name);
  return {units.begin(), units.end()};
}

uint64_t SetOf(std::string_view name) { return VolumeSet(UnitsOf(name)); }

Member MemberOf(const RarMember &member) {
  return {.size = member.unpacked_size,
          .crc32 = member.crc32,
          .name_end = NameEnd(UnitsOf(member.name)),
          .volume_set = SetOf(member.name)};
}

bool IsEmpty(const RarMember &member) {
  return !member.unknown_size && member.unpacked_size == 0;
}

bool IsPacked(const RarMember &member) {
  return member.method != 0 && !member.directory && !IsEmpty(member);
}

// Whether its bytes lie in the volumes as they are.
bool IsStored(const RarMember &member) {
  uint64_t size = 0;
  for (const RarMember::Part &part : member.parts) size += part.size;
  return member.method == 0 && size == member.unpacked_size;
}

absl::Status WhyNotToUnpack(const RarMember &member) {
  if (member.encrypted) return absl::PermissionDeniedError("It is encrypted");
  if (member.split_before || member.split_after) {
    return absl::NotFoundError("A volume that has some of it is missing");
  }
  if (member.unknown_size) {
    return absl::UnimplementedError("Its size is not known");
  }
  if (member.method == 0 && !member.directory && !IsStored(member)) {
    return absl::DataLossError("What is stored is not as long as it says");
  }
  constexpr int kOldest = 29;
  if (member.method != 0 && member.version < kOldest) {
    return absl::UnimplementedError("A method of RAR 2 or before");
  }
  constexpr int kNewest = 50;
  if (member.method != 0 && member.version > kNewest) {
    return absl::UnimplementedError("A method of RAR 7");
  }
  return absl::OkStatus();
}

}  // namespace

ArchiveIndex::ArchiveIndex(const std::string &scratch,
                           const CheckpointSpacing &spacing)
    : directory_(scratch),
      spacing_(spacing),
      slice_(SliceFunction()),
      unpack_(UnpackFunction(scratch)),
      unpack_checkpointer_{.function = CheckpointedUnpackFunction(scratch),
                           .write = WriteUnpackCheckpoints},
      gather_(GatherFunction()),
      unrar4_(Unrar4Function(scratch)),
      unrar4_checkpointer_{.function = CheckpointedUnrar4Function(scratch),
                           .write = WriteUnrar4Checkpoints},
      unrar5_(Unrar5Function(scratch)),
      unrar5_checkpointer_{.function = CheckpointedUnrar5Function(scratch),
                           .write = WriteUnrar5Checkpoints} {}

absl::StatusOr<bool> ArchiveIndex::IsArchive(const Bytes &bytes) {
  ASSIGN_OR_RETURN(Format format, FormatOf(bytes));
  return format != Format::kNone;
}

void ArchiveIndex::AddObject(const ObjectId &id, uint64_t size, Way way) {
  // The archive being read may itself be made from an earlier one.
  size_t archive = objects_.at(way.inputs.at(0)).archive;
  AddNew(id, {.archive = archive, .size = size, .way = std::move(way)});
}

void ArchiveIndex::AddNew(const ObjectId &id, Object object) {
  if (objects_.try_emplace(id, std::move(object)).second) order_.push_back(id);
}

void ArchiveIndex::AddProblem(const Place &place, const std::string &where,
                              const absl::Status &why) {
  archives_[place.archive].problems.push_back(
      where.empty() ? why.ToString()
                    : absl::StrCat(where, ": ", why.ToString()));
}

void ArchiveIndex::Lose(const Place &place, const Member &member,
                        const std::string &where, const absl::Status &why) {
  if (member.size == 0) return;
  lost_[member.size].push_back(
      {.crc32 = member.crc32,
       .why = absl::StrCat(archives_[place.archive].name,
                           " has it but cannot be read (", where, ": ",
                           why.ToString(), ")")});
}

absl::Status ArchiveIndex::Add(std::string name,
                               std::unique_ptr<const Bytes> bytes) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  uint64_t size = bytes->size();
  uint64_t set = SetOf(name);
  archives_.push_back({.name = std::move(name),
                       .bytes = std::move(bytes),
                       .id = id,
                       .problems = {}});
  // One that is in another is still made from that.
  AddNew(id, {.archive = archives_.size() - 1,
              .size = size,
              .way = {.function = nullptr, .parameters = "", .inputs = {}}});
  Place place = {.name = "",
                 .id = id,
                 .bytes = archives_.back().bytes.get(),
                 .archive = archives_.size() - 1};
  absl::Status status = ReadArchive(place, set, waiting_);
  if (!status.ok()) AddProblem(place, "", status);
  return absl::OkStatus();
}

void ArchiveIndex::ReadVolumes() {
  ReadSets(waiting_);
  waiting_ = Volumes();
}

absl::Status ArchiveIndex::ReadArchive(const Place &place, uint64_t set,
                                       Volumes &waiting) {
  if (place.depth > kMostDepth) {
    return absl::UnimplementedError("Too many archives, each in the next");
  }
  ASSIGN_OR_RETURN(Format format, FormatOf(*place.bytes));
  if (format == Format::kRar) {
    ASSIGN_OR_RETURN(RarArchive archive, ReadRarVolume(*place.bytes));
    if (!archive.is_volume || set == 0) return ReadRar({place});
    // Each is an open file until the last volume was found.
    constexpr size_t kMostSpools = 200;
    if (place.spool != nullptr && !waiting.spools.contains(place.spool)) {
      if (waiting.spools.size() == kMostSpools) {
        return absl::UnimplementedError("Too many volumes in one archive");
      }
      waiting.spools.insert(place.spool);
    }
    waiting.all.push_back({.place = place, .set = set});
    return absl::OkStatus();
  }
  if (!searched_.insert(place.id).second) return absl::OkStatus();
  switch (format) {
    case Format::kNone:
    case Format::kRar:
      return absl::OkStatus();
    case Format::k7z:
      return Read7z(place);
    case Format::kZip:
      return ReadZip(place);
  }
}

absl::Status ArchiveIndex::Read7z(const Place &place) {
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(*place.bytes));
  Volumes waiting;
  for (size_t i = 0; i < archive.blocks.size(); ++i) {
    std::string where = absl::StrCat(place.name, "block ", i);
    absl::Status status = archive.blocks[i].status();
    if (status.ok())
      status = ReadBlock(place, *archive.blocks[i], where, waiting);
    if (!status.ok()) AddProblem(place, where, status);
  }
  ReadSets(waiting);
  return absl::OkStatus();
}

absl::Status ArchiveIndex::ReadZip(const Place &place) {
  ASSIGN_OR_RETURN(ZipArchive archive, ReadZipArchive(*place.bytes));
  Volumes waiting;
  for (size_t i = 0; i < archive.members.size(); ++i) {
    const ZipMember &member = archive.members[i];
    if (member.directory || member.unpacked_size == 0) continue;
    std::string where = absl::StrCat(place.name, "member ", i);
    absl::Status status = ReadZipMember(place, member, where, waiting);
    if (!status.ok()) AddProblem(place, where, status);
  }
  ReadSets(waiting);
  return absl::OkStatus();
}

absl::Status ArchiveIndex::ReadZipMember(const Place &place,
                                         const ZipMember &member,
                                         const std::string &where,
                                         Volumes &waiting) {
  absl::StatusOr<ZipLocalHeader> header = ReadLocalHeader(*place.bytes, member);
  absl::Status status = header.status();
  if (status.ok() && member.is_encrypted()) {
    status = absl::PermissionDeniedError("It is encrypted");
  }
  if (status.ok()) return ReadBlock(place, header->block, where, waiting);
  Lose(place,
       {.size = member.unpacked_size,
        .crc32 = member.crc32,
        .name_end = "",
        .volume_set = 0},
       where, status);
  return status;
}

absl::Status ArchiveIndex::ReadBlock(const Place &place, const Block &block,
                                     const std::string &where,
                                     Volumes &waiting) {
  if (IsStored(block)) {
    return ReadMembers(
        place,
        {.opened = {}, .bytes = place.bytes, .begin = block.inputs[0].offset},
        block.members, where, waiting);
  }
  // An error is not the archive's fault, such as no room for the file.
  const std::array<const Bytes *absl_nonnull, 1> kInputs = {place.bytes};
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> unpacked,
      unpack_->Open(UnpackParameters(block, block.unpacked_size()), kInputs));
  OpenedObjects opened;
  const Bytes &bytes = opened.Add(std::move(unpacked));
  return ReadMembers(
      place,
      {.opened = std::move(opened),
       .bytes = &bytes,
       .way =
           [&](uint64_t size) {
             double seconds = DecodeSeconds(block, block.packed_size, size);
             return Way{.function = unpack_.get(),
                        .parameters = UnpackParameters(block, size),
                        .inputs = {place.id},
                        .checkpointer = NeedsCheckpoints(size, seconds)
                                            ? &unpack_checkpointer_
                                            : nullptr};
           },
       .is_spool = true},
      block.members, where, waiting);
}

void ArchiveIndex::ReadSets(const Volumes &waiting) {
  // In the order of their first volumes.
  std::vector<std::vector<Place>> sets;
  absl::flat_hash_map<uint64_t, size_t> index;
  for (const Volume &volume : waiting.all) {
    auto [found, is_new] = index.try_emplace(volume.set, sets.size());
    if (is_new) sets.emplace_back();
    std::vector<Place> &set = sets[found->second];
    // One may be found twice, such as by two ways to it.
    if (absl::c_none_of(set, [&](const Place &place) {
          return place.id == volume.place.id;
        })) {
      set.push_back(volume.place);
    }
  }
  for (const std::vector<Place> &volumes : sets) {
    absl::Status status = ReadRar(volumes);
    if (status.ok()) continue;
    std::string where = volumes[0].name;
    // It ends as that of a part.
    if (where.ends_with(", ")) where.resize(where.size() - 2);
    AddProblem(volumes[0], where, status);
  }
}

absl::Status ArchiveIndex::ReadRar(const std::vector<Place> &volumes) {
  std::vector<const Bytes *absl_nonnull> bytes;
  for (const Place &volume : volumes) bytes.push_back(volume.bytes);
  ASSIGN_OR_RETURN(std::vector<size_t> order, OrderOfRarVolumes(bytes));
  // Each begins behind a volume that is missing.
  std::vector<std::vector<Place>> stretches;
  std::vector<ObjectId> ids;
  std::optional<RarArchive> last;
  for (size_t i : order) {
    ASSIGN_OR_RETURN(RarArchive next, ReadRarVolume(*volumes[i].bytes));
    bool follows = last.has_value();
    if (follows && last->volume_number.has_value() &&
        next.volume_number.has_value()) {
      follows = *next.volume_number <= *last->volume_number + 1;
    } else if (follows && !last->members.empty() && !next.members.empty()) {
      follows =
          last->members.back().split_after == next.members.front().split_before;
    }
    if (!follows) stretches.emplace_back();
    stretches.back().push_back(volumes[i]);
    ids.push_back(volumes[i].id);
    last = std::move(next);
  }
  if (!searched_volumes_.insert(ids).second) return absl::OkStatus();

  absl::Status status = absl::OkStatus();
  bool is_whole = stretches.size() == 1;
  for (const std::vector<Place> &stretch : stretches) {
    absl::StatusOr<RarArchive> archive = ReadRarStretch(stretch);
    if (!archive.ok()) {
      // The others may be good.
      status.Update(archive.status());
    } else if (archive->is_volume &&
               (!archive->is_first_volume || archive->more_volumes)) {
      is_whole = false;
    }
  }
  RETURN_IF_ERROR(status);
  if (!is_whole) return absl::NotFoundError("A volume is missing");
  return absl::OkStatus();
}

absl::StatusOr<RarArchive> ArchiveIndex::ReadRarStretch(
    const std::vector<Place> &ordered) {
  std::vector<const Bytes *absl_nonnull> bytes;
  for (const Place &volume : ordered) bytes.push_back(volume.bytes);
  absl::StatusOr<RarArchive> archive = ReadRarArchive(bytes);
  if (!archive.ok()) {
    // Each says by itself what it has.
    for (const Place &volume : ordered) {
      ASSIGN_OR_RETURN(RarArchive alone, ReadRarVolume(*volume.bytes));
      for (const RarMember &member : alone.members) {
        Lose(volume, MemberOf(member), absl::StrCat(volume.name, "volume"),
             archive.status());
      }
    }
    return archive.status();
  }

  const Place &first = ordered[0];
  Volumes waiting;
  const std::vector<RarMember> &members = archive->members;
  for (size_t i = 0; i < members.size(); ++i) {
    if (members[i].directory || IsEmpty(members[i])) continue;
    std::string where = absl::StrCat(first.name, "member ", i);
    absl::Status status = WhyNotToUnpack(members[i]);
    if (!status.ok()) {
      Lose(first, MemberOf(members[i]), where, status);
    } else if (IsStored(members[i])) {
      status = ReadRarMember(ordered, members[i], where, waiting);
    }
    if (!status.ok()) AddProblem(first, where, status);
  }
  for (size_t begin = 0; begin < members.size();) {
    // One that is stored, or a directory, has no part in what is solid, and may
    // lie between two that belong together.
    size_t next = begin + 1;
    while (next < members.size() &&
           (members[next].solid || !IsPacked(members[next]))) {
      ++next;
    }
    size_t end = next;
    while (end > begin + 1 && !IsPacked(members[end - 1])) --end;
    absl::Status status = ReadRarGroup(ordered, *archive, begin, end, waiting);
    if (!status.ok()) {
      AddProblem(first, absl::StrCat(first.name, "member ", begin), status);
    }
    begin = next;
  }
  ReadSets(waiting);
  return archive;
}

absl::Status ArchiveIndex::ReadRarMember(const std::vector<Place> &volumes,
                                         const RarMember &member,
                                         const std::string &where,
                                         Volumes &waiting) {
  std::vector<GatheredPart> parts;
  std::vector<const Bytes *absl_nonnull> inputs;
  std::vector<ObjectId> ids;
  for (const RarMember::Part &part : member.parts) {
    parts.push_back(
        {.input = ids.size(), .offset = part.offset, .size = part.size});
    inputs.push_back(volumes[part.volume].bytes);
    ids.push_back(volumes[part.volume].id);
  }
  std::string parameters = GatherParameters(parts);
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> gathered,
                   gather_->Open(parameters, inputs));
  OpenedObjects opened;
  const Bytes &bytes = opened.Add(std::move(gathered));
  const std::array kMembers = {MemberOf(member)};
  return ReadMembers(volumes[0],
                     {.opened = std::move(opened),
                      .bytes = &bytes,
                      .way =
                          [&](uint64_t /*size*/) {
                            return Way{.function = gather_.get(),
                                       .parameters = parameters,
                                       .inputs = ids};
                          }},
                     kMembers, where, waiting);
}

absl::Status ArchiveIndex::ReadRarGroup(const std::vector<Place> &volumes,
                                        const RarArchive &archive, size_t begin,
                                        size_t end, Volumes &waiting) {
  std::span<const RarMember> group =
      std::span(archive.members).subspan(begin, end - begin);
  std::string where = absl::StrCat(volumes[0].name, "member ", begin);
  // Up to one that cannot be unpacked, on which those behind it rest.
  std::vector<Member> members;
  std::vector<PackedRarMember> packed;
  size_t parts = 0;
  uint64_t size = 0;
  uint64_t dictionary = 0;
  bool has_packed = false;
  absl::Status status = absl::OkStatus();
  if (archive.is_volume && !archive.is_first_volume && group.front().solid) {
    status = absl::NotFoundError("A volume before it is missing");
    AddProblem(volumes[0], where, status);
  }
  for (const RarMember &member : group) {
    absl::Status why = WhyNotToUnpack(member);
    // The others do without it.
    if (!why.ok() && member.method == 0) continue;
    if (status.ok()) status = why;
    if (status.ok() && member.unpacked_size > kMostUnpacked - size) {
      status = absl::DataLossError("It is said to be too large");
      AddProblem(volumes[0], where, status);
    }
    if (!IsEmpty(member)) parts += member.parts.size();
    if (status.ok() && parts > kMostGatheredParts) {
      status = absl::UnimplementedError("Too many files are packed together");
      AddProblem(volumes[0], where, status);
    }
    // Nothing lies farther back than the first byte.
    uint64_t reach = std::min(member.dictionary, size + member.unpacked_size);
    if (status.ok() && archive.format == 5 && reach > kMostRar5Dictionary) {
      status = absl::UnimplementedError("Its dictionary is too large");
      AddProblem(volumes[0], where, status);
    }
    if (!status.ok()) {
      // The one itself is known to be lost already.
      if (!IsStored(member) && why.ok()) {
        Lose(volumes[0], MemberOf(member), where, status);
      }
      continue;
    }
    if (member.directory) continue;
    members.push_back(MemberOf(member));
    if (!IsEmpty(member)) {
      PackedRarMember &added = packed.emplace_back();
      added.size = member.unpacked_size;
      added.is_stored = member.method == 0;
      added.solid = member.solid;
      for (const RarMember::Part &part : member.parts) {
        added.parts.push_back(
            {.input = part.volume - group.front().parts.front().volume,
             .offset = part.offset,
             .size = part.size});
      }
    }
    size += member.unpacked_size;
    dictionary = std::max(dictionary, reach);
    has_packed = has_packed || (!IsEmpty(member) && !IsStored(member));
  }
  if (!has_packed) return absl::OkStatus();

  const RarMember::Part &front = group.front().parts.front();
  std::vector<const Bytes *absl_nonnull> inputs;
  std::vector<ObjectId> ids;
  for (size_t i = front.volume; i <= group.back().parts.back().volume; ++i) {
    inputs.push_back(volumes[i].bytes);
    ids.push_back(volumes[i].id);
  }
  bool is_new = archive.format == 5;
  auto parameters = [&](uint64_t part) {
    return is_new ? Unrar5Parameters(part, dictionary, packed)
                  : Unrar4Parameters(part, packed);
  };
  uint64_t packed_size = 0;
  for (const PackedRarMember &member : packed) {
    for (const GatheredPart &part : member.parts) packed_size += part.size;
  }
  const Function *absl_nonnull function = (is_new ? unrar5_ : unrar4_).get();
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> unpacked,
                   function->Open(parameters(size), inputs));
  OpenedObjects opened;
  const Bytes &bytes = opened.Add(std::move(unpacked));
  return ReadMembers(
      volumes[0],
      {.opened = std::move(opened),
       .bytes = &bytes,
       .way =
           [&](uint64_t part) {
             double seconds = is_new ? Unrar5Seconds(packed_size, part)
                                     : MostUnrar4Seconds(packed_size, part);
             const Checkpointer &checkpointer =
                 is_new ? unrar5_checkpointer_ : unrar4_checkpointer_;
             return Way{.function = function,
                        .parameters = parameters(part),
                        .inputs = ids,
                        .checkpointer = NeedsCheckpoints(part, seconds)
                                            ? &checkpointer
                                            : nullptr};
           },
       .is_spool = true},
      members, where, waiting);
}

absl::Status ArchiveIndex::ReadMembers(const Place &place, Unpacked unpacked,
                                       std::span<const Member> members,
                                       const std::string &where,
                                       Volumes &waiting) {
  struct Found {
    // Which member of the block.
    size_t index = 0;
    ObjectId id;
    uint64_t offset = 0;
    const Bytes *absl_nonnull bytes;
  };
  std::vector<Found> found;
  absl::Status status = absl::OkStatus();
  uint64_t end = unpacked.begin;
  for (size_t i = 0; i < members.size(); ++i) {
    const Member &member = members[i];
    if (!status.ok()) {
      Lose(place, member, where, status);
      continue;
    }
    absl::StatusOr<const Bytes *absl_nonnull> bytes =
        unpacked.opened.AddSlice(*unpacked.bytes, end, member.size);
    status = bytes.status();
    if (!status.ok()) {
      Lose(place, member, where, status);
      continue;
    }
    absl::StatusOr<Digest> digest = DigestOf(**bytes);
    status = digest.status();
    if (!status.ok()) {
      Lose(place, member, where, status);
      continue;
    }
    // It may still be the file that was made of it.
    if (member.crc32.value_or(digest->crc32) != digest->crc32) {
      absl::Status damaged =
          absl::DataLossError("The archive says another CRC-32");
      AddProblem(place, where, damaged);
      Lose(place, member, where, damaged);
    }
    if (member.size > 0) {
      found.push_back(
          {.index = i, .id = digest->id, .offset = end, .bytes = *bytes});
    }
    end += member.size;
  }

  ObjectId from = place.id;
  if (unpacked.way != nullptr && !found.empty()) {
    // As much as can be unpacked.
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> whole,
                     Slice(*unpacked.bytes, 0, end));
    ASSIGN_OR_RETURN(from, IdOf(*whole));
    AddObject(from, end, unpacked.way(end));
  }
  // All of them before what is in them, so that a file that is there twice is
  // made by the shorter way.
  for (const Found &member : found) {
    AddObject(
        member.id, member.bytes->size(),
        {.function = slice_.get(),
         .parameters = SliceParameters(member.offset, member.bytes->size()),
         .inputs = {from}});
  }
  // Those of the other functions lie in their inputs.
  const size_t waited = waiting.all.size();
  const Bytes *spool = unpacked.is_spool ? unpacked.bytes : place.spool;
  for (const Found &member : found) {
    std::string name = absl::StrCat(where, ", member ", member.index);
    absl::Status inner = ReadArchive({.name = absl::StrCat(name, ", "),
                                      .id = member.id,
                                      .bytes = member.bytes,
                                      .archive = place.archive,
                                      .depth = place.depth + 1,
                                      .spool = spool},
                                     members[member.index].volume_set, waiting);
    if (!inner.ok()) AddProblem(place, name, inner);
  }
  if (waiting.all.size() > waited) {
    waiting.opened.push_back(std::move(unpacked.opened));
  }
  return status;
}

absl::StatusOr<ArchiveIndex::Plan> ArchiveIndex::PlanOf(
    const IdSet &wanted,
    absl::FunctionRef<absl::StatusOr<IdSet>(const IdSet &ids)> prove_whole) {
  // Those that are to be made, with what they are made from, but for what is in
  // `whole`.
  auto closure = [&](const IdSet &whole) {
    IdSet all;
    std::vector<ObjectId> next(wanted.begin(), wanted.end());
    while (!next.empty()) {
      ObjectId id = next.back();
      next.pop_back();
      if (whole.contains(id) || !all.insert(id).second) continue;
      absl::c_copy(objects_.at(id).way.inputs, std::back_inserter(next));
    }
    return all;
  };
  IdSet made = closure({});
  absl::erase_if(made, [&](const ObjectId &id) {
    return objects_.at(id).way.function == nullptr;
  });
  ASSIGN_OR_RETURN(IdSet whole, prove_whole(made));
  IdSet needed = closure(whole);
  Planning planning;
  for (const ObjectId &id : order_) {
    if (!needed.contains(id)) continue;
    const Object &object = objects_.at(id);
    if (object.way.function == nullptr) {
      planning.plan.archives.push_back(object.archive);
      continue;
    }
    RETURN_IF_ERROR(AddConversions(id, planning));
  }
  return std::move(planning.plan);
}

absl::StatusOr<const Bytes *absl_nonnull> ArchiveIndex::Open(
    const ObjectId &id, Planning &planning, OpenedObjects &lent) const {
  const Object &object = objects_.at(id);
  if (object.way.function == nullptr) {
    return archives_[object.archive].bytes.get();
  }
  std::unique_ptr<const Bytes> found =
      planning.opened.Find(id, /*is_checked=*/false);
  if (found == nullptr) {
    OpenedObjects its_inputs;
    ASSIGN_OR_RETURN(std::vector<const Bytes *absl_nonnull> inputs,
                     OpenInputs(object.way, planning, its_inputs));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     object.way.function->Open(object.way.parameters, inputs));
    found = planning.opened.Keep(
        id, /*is_checked=*/false, /*stays=*/true,
        OpenedObjects::Join(std::move(bytes), std::move(its_inputs)));
  }
  return &lent.Add(std::move(found));
}

absl::StatusOr<std::vector<const Bytes *absl_nonnull>> ArchiveIndex::OpenInputs(
    const Way &way, Planning &planning, OpenedObjects &lent) const {
  std::vector<const Bytes *absl_nonnull> inputs;
  for (const ObjectId &input : way.inputs) {
    ASSIGN_OR_RETURN(inputs.emplace_back(), Open(input, planning, lent));
  }
  return inputs;
}

absl::Status ArchiveIndex::AddConversions(const ObjectId &id,
                                          Planning &planning) {
  const Object &object = objects_.at(id);
  const Way &way = object.way;
  Recipe recipe = {.object = id,
                   .size = object.size,
                   .function = std::string(way.function->name()),
                   .version = way.function->version(),
                   .parameters = way.parameters,
                   .inputs = way.inputs};
  auto add = [&](Recipe added) {
    planning.plan.conversions.push_back(
        {.recipe = std::move(added), .original = nullptr});
  };
  if (way.checkpointer == nullptr) {
    add(std::move(recipe));
    return absl::OkStatus();
  }
  OpenedObjects lent;
  ASSIGN_OR_RETURN(std::vector<const Bytes *absl_nonnull> inputs,
                   OpenInputs(way, planning, lent));
  constexpr mode_t kOwnerOnly = 0600;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory_,
                                O_RDWR | O_TMPFILE | O_CLOEXEC, kOwnerOnly));
  ASSIGN_OR_RETURN(
      std::vector<uint64_t> parts,
      way.checkpointer->write(way.parameters, inputs, spacing_, file));
  // The last part is their table. It may have turned out that none is needed.
  if (parts.size() == 1) {
    add(std::move(recipe));
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> checkpoints, BorrowFile(file));
  ASSIGN_OR_RETURN(ObjectId checkpoints_id, IdOf(*checkpoints));
  if (planning.checkpoints.insert(checkpoints_id).second) {
    if (scratch_ == nullptr) {
      // Nothing takes its room for archives.
      ASSIGN_OR_RETURN(scratch_,
                       Scratch::Make(directory_, /*most_unpacked=*/0));
    }
    // Each part in blocks of its own, so that a read unpacks no other.
    ASSIGN_OR_RETURN(
        const Bytes *packed,
        scratch_->MakeFile([&](const bedrock::FileDescriptor &out) {
          return WriteXzBlocks(scratch_->computing(), *checkpoints, parts, out)
              .status();
        }));
    ASSIGN_OR_RETURN(ObjectId packed_id, IdOf(*packed));
    planning.plan.kept.push_back(packed);
    add({.object = checkpoints_id,
         .size = checkpoints->size(),
         .function = std::string(scratch_->unxz()->name()),
         .version = scratch_->unxz()->version(),
         .parameters = "",
         .inputs = {packed_id}});
  }
  recipe.version = way.checkpointer->function->version();
  recipe.inputs.push_back(checkpoints_id);
  add(std::move(recipe));
  return absl::OkStatus();
}

absl::StatusOr<std::string> ArchiveIndex::WhyMissing(
    const Bytes &content) const {
  std::string why = "no archive has it";
  auto same_size = lost_.find(content.size());
  if (same_size == lost_.end()) return why;
  Crc32 crc32;
  RETURN_IF_ERROR(ForEachBlock(
      content, [&](uint64_t /*offset*/, std::span<const uint8_t> data) {
        crc32.Update(data);
        return absl::OkStatus();
      }));
  for (const Lost &lost : same_size->second) {
    if (lost.crc32 == crc32.value()) return lost.why;
  }
  return why;
}

}  // namespace refold
