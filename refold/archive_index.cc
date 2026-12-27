// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_index.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/archive_7z.h"
#include "refold/archive_functions.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/hash.h"
#include "refold/sdk.h"
#include "refold/store.h"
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

}  // namespace

ArchiveIndex::ArchiveIndex(const std::string &scratch)
    : slice_(SliceFunction()), unpack_(UnpackFunction(scratch)) {}

absl::StatusOr<bool> ArchiveIndex::IsArchive(const Bytes &bytes) {
  ASSIGN_OR_RETURN(Format format, FormatOf(bytes));
  return format != Format::kNone;
}

void ArchiveIndex::AddObject(const ObjectId &id, uint64_t size,
                             const std::shared_ptr<const Function> &function,
                             std::string parameters, const ObjectId &input) {
  // The archive being read may itself be made from an earlier one.
  size_t archive =
      function == nullptr ? archives_.size() - 1 : objects_.at(input).archive;
  bool is_new = objects_
                    .try_emplace(id, Object{.archive = archive,
                                            .size = size,
                                            .function = function,
                                            .parameters = std::move(parameters),
                                            .input = input})
                    .second;
  if (is_new) order_.push_back(id);
}

void ArchiveIndex::AddProblem(const std::string &where,
                              const absl::Status &why) {
  archives_.back().problems.push_back(
      where.empty() ? why.ToString()
                    : absl::StrCat(where, ": ", why.ToString()));
}

void ArchiveIndex::Lose(const Member &member, const std::string &where,
                        const absl::Status &why) {
  if (member.size == 0) return;
  lost_[member.size].push_back(
      {.crc32 = member.crc32,
       .why =
           absl::StrCat(archives_.back().name, " has it but cannot be read (",
                        where, ": ", why.ToString(), ")")});
}

absl::Status ArchiveIndex::Add(std::string name,
                               std::shared_ptr<const Bytes> bytes) {
  ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
  uint64_t size = bytes->size();
  archives_.push_back({.name = std::move(name),
                       .bytes = std::move(bytes),
                       .id = id,
                       .problems = {}});
  // One that is in another is still made from that.
  AddObject(id, size, nullptr, "", id);
  Place place = {.name = "", .id = id, .bytes = archives_.back().bytes};
  absl::Status status = ReadArchive(place);
  if (!status.ok()) AddProblem("", status);
  return absl::OkStatus();
}

absl::Status ArchiveIndex::ReadArchive(const Place &place) {
  if (place.depth > kMostDepth) {
    return absl::UnimplementedError("Too many archives, each in the next");
  }
  if (!searched_.insert(place.id).second) return absl::OkStatus();
  ASSIGN_OR_RETURN(Format format, FormatOf(*place.bytes));
  switch (format) {
    case Format::kNone:
      return absl::OkStatus();
    case Format::k7z:
      return Read7z(place);
    case Format::kZip:
      return ReadZip(place);
    case Format::kRar:
      return absl::UnimplementedError("rar archives cannot be unpacked yet");
  }
}

absl::Status ArchiveIndex::Read7z(const Place &place) {
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(*place.bytes));
  for (size_t i = 0; i < archive.blocks.size(); ++i) {
    std::string where = absl::StrCat(place.name, "block ", i);
    absl::Status status = archive.blocks[i].status();
    if (status.ok()) status = ReadBlock(place, *archive.blocks[i], where);
    if (!status.ok()) AddProblem(where, status);
  }
  return absl::OkStatus();
}

absl::Status ArchiveIndex::ReadZip(const Place &place) {
  ASSIGN_OR_RETURN(ZipArchive archive, ReadZipArchive(*place.bytes));
  for (size_t i = 0; i < archive.members.size(); ++i) {
    const ZipMember &member = archive.members[i];
    if (member.directory || member.unpacked_size == 0) continue;
    std::string where = absl::StrCat(place.name, "member ", i);
    absl::Status status = ReadZipMember(place, member, where);
    if (!status.ok()) AddProblem(where, status);
  }
  return absl::OkStatus();
}

absl::Status ArchiveIndex::ReadZipMember(const Place &place,
                                         const ZipMember &member,
                                         const std::string &where) {
  absl::StatusOr<ZipLocalHeader> header = ReadLocalHeader(*place.bytes, member);
  absl::Status status = header.status();
  if (status.ok() && member.is_encrypted()) {
    status = absl::PermissionDeniedError("It is encrypted");
  }
  if (status.ok()) return ReadBlock(place, header->block, where);
  Lose({.size = member.unpacked_size,
        .crc32 = member.crc32,
        .name_end = "",
        .volume_set = 0},
       where, status);
  return status;
}

absl::Status ArchiveIndex::ReadBlock(const Place &place, const Block &block,
                                     const std::string &where) {
  // Where the members lie, and from where on.
  Place from = place;
  uint64_t begin = 0;
  bool is_stored = IsStored(block);
  absl::Status status;
  if (is_stored) {
    begin = block.inputs[0].offset;
  } else {
    absl::StatusOr<std::shared_ptr<const Bytes>> unpacked = unpack_->Open(
        UnpackParameters(block, block.unpacked_size()), {place.bytes});
    // Not the archive's fault, such as no room for the file.
    RETURN_IF_ERROR(unpacked.status());
    from.bytes = *std::move(unpacked);
  }

  struct Found {
    // Which member of the block.
    size_t index = 0;
    ObjectId id;
    uint64_t offset = 0;
    std::shared_ptr<const Bytes> bytes;
  };
  std::vector<Found> found;
  uint64_t end = begin;
  for (size_t i = 0; i < block.members.size(); ++i) {
    const Member &member = block.members[i];
    if (!status.ok()) {
      Lose(member, where, status);
      continue;
    }
    absl::StatusOr<std::shared_ptr<const Bytes>> bytes =
        Slice(from.bytes, end, member.size);
    status = bytes.status();
    if (!status.ok()) {
      Lose(member, where, status);
      continue;
    }
    absl::StatusOr<Digest> digest = DigestOf(**bytes);
    status = digest.status();
    if (!status.ok()) {
      Lose(member, where, status);
      continue;
    }
    // It may still be the file that was made of it.
    if (member.crc32.value_or(digest->crc32) != digest->crc32) {
      absl::Status damaged =
          absl::DataLossError("The archive says another CRC-32");
      AddProblem(where, damaged);
      Lose(member, where, damaged);
    }
    if (member.size > 0) {
      found.push_back({.index = i,
                       .id = digest->id,
                       .offset = end,
                       .bytes = *std::move(bytes)});
    }
    end += member.size;
  }

  if (!is_stored && !found.empty()) {
    // As much as can be unpacked.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> whole,
                     Slice(from.bytes, 0, end));
    ASSIGN_OR_RETURN(from.id, IdOf(*whole));
    AddObject(from.id, end, unpack_, UnpackParameters(block, end), place.id);
  }
  // All of them before what is in them, so that a file that is there twice is
  // made by the shorter way.
  for (const Found &member : found) {
    AddObject(member.id, member.bytes->size(), slice_,
              SliceParameters(member.offset, member.bytes->size()), from.id);
  }
  for (const Found &member : found) {
    std::string name = absl::StrCat(where, ", member ", member.index);
    absl::Status inner = ReadArchive({.name = absl::StrCat(name, ", "),
                                      .id = member.id,
                                      .bytes = member.bytes,
                                      .depth = place.depth + 1});
    if (!inner.ok()) AddProblem(name, inner);
  }
  return status;
}

absl::StatusOr<ArchiveIndex::Plan> ArchiveIndex::PlanOf(
    const IdSet &wanted,
    absl::FunctionRef<absl::StatusOr<IdSet>(const IdSet &ids)> prove_whole)
    const {
  // Those that are to be made, with what they are made from, but for what is in
  // `whole`.
  auto closure = [&](const IdSet &whole) {
    IdSet all;
    for (ObjectId id : wanted) {
      while (!whole.contains(id) && all.insert(id).second) {
        id = objects_.at(id).input;
      }
    }
    return all;
  };
  IdSet made = closure({});
  absl::erase_if(made, [&](const ObjectId &id) {
    return objects_.at(id).function == nullptr;
  });
  ASSIGN_OR_RETURN(IdSet whole, prove_whole(made));
  IdSet needed = closure(whole);
  Plan plan;
  for (const ObjectId &id : order_) {
    if (!needed.contains(id)) continue;
    const Object &object = objects_.at(id);
    if (object.function == nullptr) {
      plan.archives.push_back(object.archive);
      continue;
    }
    plan.conversions.push_back(
        {.recipe = {.object = id,
                    .size = object.size,
                    .function = std::string(object.function->name()),
                    .version = object.function->version(),
                    .parameters = object.parameters,
                    .inputs = {object.input}},
         .original = nullptr});
  }
  return plan;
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
