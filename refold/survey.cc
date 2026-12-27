// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/survey.h"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "nlohmann/json.hpp"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/cd_image_scanner.h"
#include "refold/content_type.h"
#include "refold/hash.h"
#include "refold/lzma_source.h"
#include "refold/measure.h"
#include "refold/member_scanner.h"
#include "refold/zip_archive.h"
#include "refold/zlib_matcher.h"

namespace refold {
namespace {

// An archive this deep inside others is not looked into: a file can hold
// itself.
constexpr int kDeepest = 8;

// The members of a zip archive whose record is written at once: few enough that
// little is lost with it, and enough that the file is not made of tiny records.
constexpr size_t kMostGrouped = 1000;
constexpr uint64_t kMostGroupedBytes = uint64_t{256} << 20;
// What an empty member of an archive inside takes from the allowance: about as
// much as can be decoded while its headers are read.
constexpr uint64_t kEmptyMemberCost = uint64_t{64} << 10;

constexpr std::string_view kUnknownFormat = "not a 7z or zip archive";

// The word for a failure in the summary. A message may hold a name, so it goes
// only into the records.
std::string_view ReasonOf(const absl::Status &status) {
  if (absl::IsUnimplemented(status)) return "unsupported";
  if (absl::IsDataLoss(status)) return "damaged";
  if (absl::IsResourceExhausted(status)) return "memory";
  if (absl::IsInvalidArgument(status)) return kUnknownFormat;
  if (absl::IsOutOfRange(status)) return "too large to copy";
  return "input or output";
}

Json Failure(std::string_view reason, const absl::Status &status) {
  Json record = {{"reason", reason}, {"detail", status.ToString()}};
  // Another run may have more memory, or a disk that works.
  if (reason == "memory" || reason == "input or output") {
    record["retry"] = true;
  }
  return record;
}

double Seconds(absl::Duration duration) {
  return absl::ToDoubleSeconds(duration);
}

std::string Hexadecimal(std::span<const uint8_t> bytes) {
  std::string text;
  for (uint8_t byte : bytes) absl::StrAppendFormat(&text, "%02x", byte);
  return text;
}

Json CoderJson(const Coder &coder) {
  Json json = {{"method", MethodName(coder.method)},
               {"properties", Hexadecimal(coder.props)},
               {"unpacked", coder.unpacked_size}};
  std::span<const uint8_t> props = coder.props;
  if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
    absl::StatusOr<uint64_t> dictionary = LzmaDictionarySize(*format, props);
    if (dictionary.ok()) json["dictionary"] = *dictionary;
    // LZMA2 has them in its chunks.
    if (format == LzmaFormat::kLzma && dictionary.ok()) {
      json["lc"] = props[0] % 9;
      json["lp"] = props[0] / 9 % 5;
      json["pb"] = props[0] / 45;
    }
  }
  if (coder.method == Method::kPpmd) {
    if (absl::StatusOr<PpmdProps> ppmd = ParsePpmdProps(props); ppmd.ok()) {
      json["order"] = ppmd->order;
      json["memory"] = ppmd->memory;
    }
  }
  if (coder.method == Method::kDelta && props.size() == 1) {
    json["distance"] = props[0] + 1;
  }
  return json;
}

Json SpacingJson(const SpacingReport &report) {
  const IndexSize &index = report.index;
  return {{"spacing", report.spacing},
          {"checkpoints", index.checkpoints},
          {"full_window_bytes", index.full_window_bytes},
          {"needed_bytes", index.needed_bytes},
          {"ranges", index.ranges},
          {"range_table_bytes", index.range_table_bytes},
          {"state_bytes", index.state_bytes},
          {"index_bytes", index.TotalBytes()},
          {"largest_checkpoint_bytes", index.largest_bytes},
          {"zstd_checkpoints", index.compressed_checkpoints},
          {"zstd_from_bytes", index.compressed_from_bytes},
          {"zstd_bytes", index.compressed_bytes},
          {"movable_checkpoints", index.movable_checkpoints},
          {"moved_index_bytes", index.moved_total_bytes},
          {"typical_segment_cpu_seconds", Seconds(report.typical_segment)},
          {"worst_segment_cpu_seconds", Seconds(report.worst_segment)}};
}

Json CdCodedJson(const CdCodedCounts &counts) {
  return {{"sectors", counts.sectors},
          {"exact", counts.exact},
          {"wrong_edc", counts.wrong_edc},
          {"wrong_ecc", counts.wrong_ecc},
          {"wrong_edc_and_ecc", counts.wrong_edc_and_ecc},
          {"wrong_zeros", counts.wrong_zeros}};
}

absl::StatusOr<Json> Survey(const bedrock::FileDescriptor &file, int depth,
                            const MeasureOptions &options,
                            SurveyCallbacks callbacks);

// The record of an archive inside another, with those of its blocks.
absl::StatusOr<Json> SurveyNested(
    const absl::StatusOr<bedrock::FileDescriptor> &file, int depth,
    const MeasureOptions &options) {
  if (!file.ok()) return Failure(ReasonOf(file.status()), file.status());
  if (depth > kDeepest) {
    return Failure("too deep", absl::OutOfRangeError("Too many archives deep"));
  }
  Json blocks = Json::array();
  ASSIGN_OR_RETURN(Json record,
                   Survey(*file, depth, options,
                          {.find_block = [](size_t) { return Json(); },
                           .on_block =
                               [&](size_t, const Json &block) {
                                 blocks.push_back(block);
                                 return absl::OkStatus();
                               }}));
  record["block_records"] = std::move(blocks);
  return record;
}

absl::StatusOr<Json> MemberJson(const MemberReport &member, int depth,
                                const MeasureOptions &options) {
  Json json = {{"size", member.size}};
  if (member.crc32.has_value()) {
    json["crc32"] = absl::StrFormat("%08x", *member.crc32);
  }
  json["blake3"] = member.blake3;
  json["type"] = member.type.name;
  json["kind"] = member.type.kind;
  if (member.archive.has_value()) {
    ASSIGN_OR_RETURN(json["archive"],
                     SurveyNested(*member.archive, depth + 1, options));
  }
  if (member.cd_image.has_value()) {
    json["cd_image"] = member.cd_image->ok()
                           ? CdImageJson(**member.cd_image)
                           : Failure(ReasonOf(member.cd_image->status()),
                                     member.cd_image->status());
  }
  if (member.may_have_subchannels) json["may_have_subchannels"] = true;
  return json;
}

Json ZlibJson(const ZlibMatch &match) {
  Json settings = Json::array();
  for (const ZlibSettings &one : match.settings) {
    settings.push_back({{"level", one.level}, {"memory", one.memory}});
  }
  return {{"settings", std::move(settings)},
          {"longest_prefix", match.longest_prefix},
          {"complete", match.is_complete}};
}

// What the headers say of a block.
Json BlockJson(const Block &block) {
  Json coders = Json::array();
  for (const Coder &coder : block.coders) coders.push_back(CoderJson(coder));
  return {{"method", MethodNames(block)},
          {"coders", std::move(coders)},
          {"packed", block.packed_size},
          {"unpacked", block.unpacked_size()},
          {"member_count", block.members.size()}};
}

absl::StatusOr<Json> SurveyBlock(const bedrock::FileDescriptor &file,
                                 const absl::StatusOr<Block> &block, int depth,
                                 MeasureOptions options) {
  // One for all that is inside the outermost block.
  MemberAllowance allowance = options.limits;
  if (options.allowance == nullptr) options.allowance = &allowance;
  if (!block.ok()) return Failure(ReasonOf(block.status()), block.status());
  Json json = BlockJson(*block);
  absl::StatusOr<BlockReport> report = MeasureBlock(file, *block, options);
  if (absl::IsCancelled(report.status())) return report.status();
  if (!report.ok()) {
    bool encrypted = absl::c_any_of(block->coders, [](const Coder &coder) {
      return coder.method == Method::kAes;
    });
    json.update(Failure(encrypted ? "encrypted" : ReasonOf(report.status()),
                        report.status()));
    return json;
  }
  json["checked"] = report->checked_bytes;
  json["decoder_memory"] = report->decoder_memory;
  json["decode_cpu_seconds"] = Seconds(report->decode_cpu);
  json["decode_wall_seconds"] = Seconds(report->decode_wall);
  json["dictionary_resets"] = report->resets.dictionary;
  json["state_resets"] = report->resets.state;
  json["longest_run"] = report->resets.longest_run;
  json["packed_blake3"] = report->packed_hashes;
  if (report->zlib.has_value()) json["zlib"] = ZlibJson(*report->zlib);
  json["spacings"] = Json::array();
  for (const SpacingReport &spacing : report->spacings) {
    json["spacings"].push_back(SpacingJson(spacing));
  }
  json["members"] = Json::array();
  for (const MemberReport &member : report->members) {
    ASSIGN_OR_RETURN(Json one, MemberJson(member, depth, options));
    // Whatever was inside has to be read out of this block again.
    if (one.contains("archive") && Has(one["archive"], "retry")) {
      json["retry"] = true;
    }
    json["members"].push_back(std::move(one));
  }
  if (report->unopened_members > 0) {
    json["unopened_members"] = report->unopened_members;
  }
  if (report->more_members.empty()) return json;
  json["more_members"] = Json::array();
  for (const MemberCount &count : report->more_members) {
    json["more_members"].push_back({{"type", count.type.name},
                                    {"kind", count.type.kind},
                                    {"size_bits", count.size_bits},
                                    {"members", count.members},
                                    {"bytes", count.bytes}});
  }
  return json;
}

// Whether a 7z start header, at the front of `file`, puts the archive's end
// beyond the file's: it is cut, or it is the first volume of several.
bool EndsTooEarly(const bedrock::FileDescriptor &file, uint64_t size) {
  std::array<uint8_t, 32> start{};
  FileSource source(file, 0, std::min<uint64_t>(size, start.size()));
  absl::StatusOr<size_t> count = ReadUpTo(source, start);
  if (!count.ok() || *count < start.size()) return false;
  auto load = [&](size_t offset) {
    uint64_t value = 0;
    for (size_t i = 8; i > 0; --i) value = value << 8 | start[offset + i - 1];
    return value;
  };
  uint64_t rest = size - start.size();
  uint64_t header_offset = load(12);
  return header_offset > rest || load(20) > rest - header_offset;
}

// Adds the bytes [begin, end) of the file. kCancelled soon after `stop` is
// set.
absl::Status HashRange(const bedrock::FileDescriptor &file, uint64_t begin,
                       uint64_t end, const bedrock::TerminationFlag &stop,
                       Blake3 &hash) {
  std::vector<uint8_t> buffer(
      static_cast<size_t>(std::min<uint64_t>(uint64_t{1} << 16, end - begin)));
  FileSource source(file, begin, end - begin);
  while (true) {
    if (stop.IsSet()) return absl::CancelledError("Stopped by a signal");
    ASSIGN_OR_RETURN(size_t count, source.Read(buffer));
    if (count == 0) return absl::OkStatus();
    hash.Update(std::span(buffer).first(count));
  }
}

// The BLAKE3 of the parts of the file that are not packed streams.
absl::StatusOr<std::string> HashHeaders(const bedrock::FileDescriptor &file,
                                        const ArchiveFacts &facts,
                                        uint64_t size,
                                        const bedrock::TerminationFlag &stop) {
  Blake3 hash;
  RETURN_IF_ERROR(HashRange(file, 0, facts.packed_begin, stop, hash));
  RETURN_IF_ERROR(
      HashRange(file, std::min(facts.packed_end, size), size, stop, hash));
  return hash.Hex();
}

void UpdateWithText(Blake3 &hash, const Json &text) {
  std::string bytes = text.get<std::string>();
  hash.Update(bedrock::BlobOf(bytes));
}

// What all formats have in the record of an archive.
Json ArchiveJson(std::string_view format, const ArchiveFacts &facts,
                 size_t blocks, uint64_t header_bytes) {
  return {{"format", format},
          {"blocks", blocks},
          {"header_bytes", header_bytes},
          {"files", facts.files},
          {"empty_files", facts.empty_files},
          {"directories", facts.directories},
          {"with_modification_time", facts.with_modification_time},
          {"with_creation_time", facts.with_creation_time},
          {"with_attributes", facts.with_attributes},
          {"duplicate_names", facts.duplicate_names},
          {"unsafe_names", facts.unsafe_names}};
}

// Whether a block that unpacks to this much may be measured, which takes it
// from the allowance.
bool TakeBlock(MemberAllowance &allowance, uint64_t unpacked) {
  if (allowance.blocks == 0 || allowance.bytes < unpacked) return false;
  --allowance.blocks;
  allowance.bytes -= unpacked;
  return true;
}

// The records of an archive's blocks, as they are finished.
class Blocks {
 public:
  Blocks(const bedrock::FileDescriptor &file, const MeasureOptions &options,
         SurveyCallbacks callbacks)
      : file_(file), options_(options), callbacks_(callbacks) {}

  // Passes over the next block, as the allowance is too small.
  void PassOver() {
    ++count_;
    ++unmeasured_;
    all_read_ = false;
  }

  // Takes the record of the next block from an earlier run, or measures it.
  absl::Status Add(absl::FunctionRef<absl::StatusOr<Json>()> survey) {
    size_t index = count_++;
    Json record = callbacks_.find_block(index);
    if (record.is_null()) {
      ASSIGN_OR_RETURN(record, survey());
      RETURN_IF_ERROR(callbacks_.on_block(index, record));
    }
    retry_ = retry_ || Has(record, "retry");
    all_read_ = all_read_ && record.contains("packed_blake3");
    if (!all_read_) return absl::OkStatus();
    for (const Json &hash : record["packed_blake3"]) {
      UpdateWithText(content_, hash);
    }
    return absl::OkStatus();
  }

  // Adds what they say together to the archive's record. The error is
  // kCancelled.
  absl::Status Finish(const ArchiveFacts &facts, uint64_t size, Json &archive) {
    if (unmeasured_ > 0) archive["unmeasured_blocks"] = unmeasured_;
    if (retry_) archive["retry"] = true;
    if (!all_read_) return absl::OkStatus();
    absl::StatusOr<std::string> headers =
        HashHeaders(file_, facts, size, *options_.stop);
    if (absl::IsCancelled(headers.status())) return headers.status();
    if (!headers.ok()) {
      archive.update(Failure(ReasonOf(headers.status()), headers.status()));
      return absl::OkStatus();
    }
    content_.Update(bedrock::BlobOf(*headers));
    archive["content_id"] = content_.Hex();
    return absl::OkStatus();
  }

 private:
  const bedrock::FileDescriptor &file_;
  const MeasureOptions &options_;
  SurveyCallbacks callbacks_;
  size_t count_ = 0;
  uint64_t unmeasured_ = 0;
  bool retry_ = false;
  bool all_read_ = true;
  Blake3 content_;
};

// Whether its few bytes, if any, can only be those of nothing.
bool IsEmpty(const ZipMember &member) {
  constexpr uint16_t kDeflated = 8;
  constexpr uint64_t kEmptyDeflate = 2;
  return member.unpacked_size == 0 &&
         (member.packed_size == 0 ||
          (member.method == kDeflated && member.packed_size == kEmptyDeflate));
}

// The record of a member of a zip archive, which is that of a block. `hash`
// gets a hash of all bytes up to the next member.
absl::StatusOr<Json> SurveyZipMember(const bedrock::FileDescriptor &file,
                                     const ZipMember &member, int depth,
                                     const MeasureOptions &options,
                                     absl::StatusOr<Blake3> &hash) {
  auto add_range = [&](uint64_t begin, uint64_t end) {
    if (!hash.ok()) return;
    Blake3 range;
    if (absl::Status status = HashRange(file, begin, end, *options.stop, range);
        !status.ok()) {
      hash = status;
      return;
    }
    UpdateWithText(*hash, range.Hex());
  };
  absl::StatusOr<ZipLocalHeader> header = ReadLocalHeader(file, member);
  Json zip = {{"method", member.method},
              {"flags", member.flags},
              {"made_by", member.made_by},
              {"version_needed", member.version_needed},
              {"attributes", member.attributes},
              {"extra_fields", member.extra_fields},
              {"zip64", member.zip64}};
  if (!header.ok()) {
    add_range(member.begin, member.end);
    if (absl::IsCancelled(hash.status())) return hash.status();
    Json json = Failure(ReasonOf(header.status()), header.status());
    json["zip"] = std::move(zip);
    return json;
  }
  zip["local_extra_fields"] = header->extra_fields;
  zip["local_header_matches"] = header->matches_directory;
  Json json;
  if (IsEmpty(member)) {
    json = BlockJson(header->block);
    json["empty"] = true;
  } else if (member.is_encrypted()) {
    json = BlockJson(header->block);
    json.update(Failure("encrypted", absl::UnimplementedError("Encrypted")));
  } else {
    ASSIGN_OR_RETURN(json, SurveyBlock(file, header->block, depth, options));
  }
  json["zip"] = std::move(zip);
  uint64_t packed_end = header->packed_begin + header->block.packed_size;
  add_range(member.begin, header->packed_begin);
  if (!json.contains("packed_blake3")) {
    add_range(header->packed_begin, packed_end);
  } else if (hash.ok()) {
    UpdateWithText(*hash, json["packed_blake3"][0]);
  }
  add_range(packed_end, member.end);
  if (absl::IsCancelled(hash.status())) return hash.status();
  return json;
}

// The record of members that lie one after the other.
absl::StatusOr<Json> SurveyZipGroup(const bedrock::FileDescriptor &file,
                                    std::span<const ZipMember> members,
                                    int depth, MeasureOptions options) {
  // As in SurveyBlock.
  MemberAllowance allowance = options.limits;
  if (options.allowance == nullptr) options.allowance = &allowance;
  Json json = {{"streams", Json::array()}};
  absl::StatusOr<Blake3> hash = Blake3();
  uint64_t unmeasured = 0;
  uint64_t empty = 0;
  for (const ZipMember &member : members) {
    if (options.stop->IsSet()) {
      return absl::CancelledError("Stopped by a signal");
    }
    if (depth > 0) {
      bool taken = false;
      if (IsEmpty(member)) {
        // It leaves no record, but takes time.
        taken = options.allowance->bytes >= kEmptyMemberCost;
        if (taken) options.allowance->bytes -= kEmptyMemberCost;
      } else {
        taken = TakeBlock(*options.allowance, member.unpacked_size);
      }
      if (!taken) {
        ++unmeasured;
        continue;
      }
    }
    ASSIGN_OR_RETURN(Json one,
                     SurveyZipMember(file, member, depth, options, hash));
    if (Has(one, "retry")) json["retry"] = true;
    // Only the archive's record counts those.
    if (Has(one, "empty")) {
      ++empty;
      continue;
    }
    // One that only seemed empty has a record after all.
    if (depth > 0 && IsEmpty(member) && !TakeBlock(*options.allowance, 0)) {
      ++unmeasured;
      continue;
    }
    json["streams"].push_back(std::move(one));
  }
  if (empty > 0) json["empty_streams"] = empty;
  if (unmeasured > 0) {
    json["unmeasured_blocks"] = unmeasured;
  } else if (hash.ok()) {
    json["packed_blake3"] = {hash->Hex()};
  } else {
    json.update(Failure(ReasonOf(hash.status()), hash.status()));
  }
  return json;
}

// How many of the first `members` make the next group.
size_t GroupSize(std::span<const ZipMember> members) {
  uint64_t packed = 0;
  size_t count = 0;
  while (count < std::min(members.size(), kMostGrouped) &&
         (count == 0 ||
          members[count].packed_size <= kMostGroupedBytes - packed)) {
    packed += std::min(members[count++].packed_size, kMostGroupedBytes);
  }
  return count;
}

absl::StatusOr<Json> SurveyZip(const bedrock::FileDescriptor &file,
                               uint64_t size, int depth,
                               const MeasureOptions &options,
                               SurveyCallbacks callbacks) {
  absl::StatusOr<ZipArchive> archive = ReadZipArchive(file);
  if (!archive.ok()) {
    return Failure(ReasonOf(archive.status()), archive.status());
  }
  Blocks blocks(file, options, callbacks);
  size_t groups = 0;
  for (std::span<const ZipMember> rest = archive->members; !rest.empty();) {
    std::span<const ZipMember> group = rest.first(GroupSize(rest));
    rest = rest.subspan(group.size());
    RETURN_IF_ERROR(blocks.Add(
        [&] { return SurveyZipGroup(file, group, depth, options); }));
    ++groups;
  }
  Json json = ArchiveJson("zip", archive->facts, groups,
                          size - std::min(size, archive->packed_bytes));
  json["encrypted"] = absl::c_any_of(
      archive->members,
      [](const ZipMember &member) { return member.is_encrypted(); });
  json["zip64"] = archive->zip64;
  json["mark"] = ZipMarkName(archive->mark);
  json["comment_bytes"] = archive->comment_bytes;
  RETURN_IF_ERROR(blocks.Finish(archive->facts, size, json));
  return json;
}

absl::StatusOr<Json> Survey7z(const bedrock::FileDescriptor &file,
                              uint64_t size, int depth,
                              const MeasureOptions &options,
                              SurveyCallbacks callbacks) {
  absl::StatusOr<Archive7z> archive = ReadArchive7z(file);
  if (!archive.ok()) {
    std::string_view reason = ReasonOf(archive.status());
    if (reason == "damaged" && EndsTooEarly(file, size)) {
      reason = "cut or multi-volume";
    }
    // Encryption is the one coder of a header that the SDK does not know.
    if (reason == "unsupported") reason = "encrypted header";
    return Failure(reason, archive.status());
  }
  bool solid = false;
  bool encrypted = false;
  Blocks blocks(file, options, callbacks);
  for (const absl::StatusOr<Block> &block : archive->blocks) {
    if (block.ok()) {
      solid = solid || block->members.size() > 1;
      encrypted =
          encrypted || absl::c_any_of(block->coders, [](const Coder &coder) {
            return coder.method == Method::kAes;
          });
    }
    if (depth > 0 && !TakeBlock(*options.allowance,
                                block.ok() ? block->unpacked_size() : 0)) {
      blocks.PassOver();
      continue;
    }
    RETURN_IF_ERROR(
        blocks.Add([&] { return SurveyBlock(file, block, depth, options); }));
  }
  const ArchiveFacts &facts = archive->facts;
  Json json = ArchiveJson("7z", facts, archive->blocks.size(),
                          size - (facts.packed_end - facts.packed_begin));
  json["solid"] = solid;
  json["encrypted"] = encrypted;
  RETURN_IF_ERROR(blocks.Finish(facts, size, json));
  return json;
}

absl::StatusOr<Json> Survey(const bedrock::FileDescriptor &file, int depth,
                            const MeasureOptions &options,
                            SurveyCallbacks callbacks) {
  absl::StatusOr<struct stat> stat = bedrock::syscalls::fstat(file);
  if (!stat.ok()) return Failure(ReasonOf(stat.status()), stat.status());
  uint64_t size = static_cast<uint64_t>(stat->st_size);
  std::array<uint8_t, 8> bytes{};
  FileSource source(file, 0, std::min<uint64_t>(size, bytes.size()));
  absl::StatusOr<size_t> count = ReadUpTo(source, bytes);
  if (!count.ok()) return Failure(ReasonOf(count.status()), count.status());
  std::string_view type = ContentTypeOf(std::span(bytes).first(*count)).name;
  if (type == "7z") return Survey7z(file, size, depth, options, callbacks);
  // A zip archive is known by its end: a program may stand in front of it.
  ASSIGN_OR_RETURN(Json json, SurveyZip(file, size, depth, options, callbacks));
  if (type == "zip" && json.value("reason", "") == kUnknownFormat) {
    json["reason"] = "cut or multi-volume";
  }
  return json;
}

}  // namespace

uint64_t NumberIn(const Json &object, std::string_view field) {
  auto found = object.find(field);
  return found != object.end() && found->is_number_integer() && *found >= 0
             ? found->get<uint64_t>()
             : 0;
}

double RealIn(const Json &object, std::string_view field) {
  auto found = object.find(field);
  return found != object.end() && found->is_number() ? found->get<double>() : 0;
}

bool Has(const Json &object, std::string_view field) {
  auto found = object.find(field);
  if (found == object.end()) return false;
  return found->is_boolean() ? found->get<bool>() : !found->empty();
}

absl::StatusOr<Json> SurveyArchive(const bedrock::FileDescriptor &file,
                                   const MeasureOptions &options,
                                   SurveyCallbacks callbacks) {
  return Survey(file, 0, options, callbacks);
}

Json CdImageJson(const CdImageCounts &counts) {
  return {{"stride", counts.stride},
          {"sectors", counts.sectors},
          {"trailing_bytes", counts.trailing_bytes},
          {"audio_sectors", counts.audio_sectors},
          {"silent_sectors", counts.silent_sectors},
          {"big_endian_sectors", counts.big_endian_sectors},
          {"flac_bytes", counts.flac_bytes},
          {"mode0_sectors", counts.mode0_sectors},
          {"mode0_not_zero", counts.mode0_not_zero},
          {"mode1", CdCodedJson(counts.mode1)},
          {"form1", CdCodedJson(counts.form1)},
          {"form2_sectors", counts.form2_sectors},
          {"form2_exact", counts.form2_exact},
          {"form2_zero_edc", counts.form2_zero_edc},
          {"form2_wrong_edc", counts.form2_wrong_edc},
          {"formless_sectors", counts.formless_sectors},
          {"unknown_mode_sectors", counts.unknown_mode_sectors},
          {"addresses_in_place", counts.addresses_in_place},
          {"addresses_elsewhere", counts.addresses_elsewhere},
          {"addresses_not_bcd", counts.addresses_not_bcd},
          {"address_jumps", counts.address_jumps},
          {"empty_subchannels", counts.empty_subchannels}};
}

Json FailureRecord(const absl::Status &status) {
  return Failure(ReasonOf(status), status);
}

}  // namespace refold
