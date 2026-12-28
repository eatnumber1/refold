// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/survey.h"

#include <sys/stat.h>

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
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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
#include "refold/clocks.h"
#include "refold/content_type.h"
#include "refold/hash.h"
#include "refold/libarchive_reader.h"
#include "refold/lzma_source.h"
#include "refold/measure.h"
#include "refold/member_name.h"
#include "refold/member_scanner.h"
#include "refold/rar4_reader.h"
#include "refold/rar_archive.h"
#include "refold/stream_reader.h"
#include "refold/unpacking_source.h"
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

constexpr std::string_view kUnknownFormat = "not a 7z, zip, rar or tar archive";
constexpr std::string_view kNotAllVolumes = "other volumes not given";

// The files of one archive.
using Volumes = std::span<const bedrock::FileDescriptor *absl_nonnull const>;

// The word for a failure in the summary. A message may hold a name, so it goes
// only into the records.
std::string_view ReasonOf(const absl::Status &status) {
  if (absl::IsUnimplemented(status)) return "unsupported";
  if (absl::IsDataLoss(status)) return "damaged";
  if (absl::IsResourceExhausted(status)) return "memory";
  if (absl::IsInvalidArgument(status)) return kUnknownFormat;
  if (absl::IsOutOfRange(status)) return "too large to copy";
  if (absl::IsPermissionDenied(status)) return "encrypted header";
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

absl::StatusOr<Json> Survey(Volumes volumes, int depth,
                            const MeasureOptions &options,
                            SurveyCallbacks callbacks);

// The record of an archive inside another, with those of its blocks.
absl::StatusOr<Json> SurveyNested(Volumes volumes, int depth,
                                  const MeasureOptions &options) {
  if (depth > kDeepest) {
    return Failure("too deep", absl::OutOfRangeError("Too many archives deep"));
  }
  Json blocks = Json::array();
  ASSIGN_OR_RETURN(Json record,
                   Survey(volumes, depth, options,
                          {.find_block = [](size_t) { return Json(); },
                           .on_block =
                               [&](size_t, const Json &block) {
                                 blocks.push_back(block);
                                 return absl::OkStatus();
                               }}));
  record["block_records"] = std::move(blocks);
  return record;
}

// Copies of the volumes of rar archives inside an archive, which are kept until
// all of them are there.
struct HeldVolumes {
  struct Volume {
    uint64_t set = 0;
    uint64_t size = 0;
    bedrock::FileDescriptor file;
  };
  std::vector<Volume> volumes;
  uint64_t bytes = 0;

  void Add(Volume volume) {
    bytes += volume.size;
    volumes.push_back(std::move(volume));
  }
  // Takes out the volumes of these sets.
  HeldVolumes Extract(absl::FunctionRef<bool(uint64_t set)> is_wanted) {
    HeldVolumes taken;
    HeldVolumes left;
    for (Volume &volume : volumes) {
      (is_wanted(volume.set) ? taken : left).Add(std::move(volume));
    }
    *this = std::move(left);
    return taken;
  }
};

// Adds the records of the archives that the volumes make to that of the block
// or the group that held them.
absl::Status SurveyHeldVolumes(HeldVolumes &held, int depth,
                               const MeasureOptions &options, Json &json) {
  absl::btree_map<uint64_t, std::vector<const bedrock::FileDescriptor *>> sets;
  for (const HeldVolumes::Volume &volume : held.volumes) {
    sets[volume.set].push_back(&volume.file);
  }
  for (const auto &[set, volumes] : sets) {
    ASSIGN_OR_RETURN(Json record, SurveyNested(volumes, depth + 1, options));
    if (Has(record, "retry")) json["retry"] = true;
    json["volume_sets"].push_back(std::move(record));
  }
  return absl::OkStatus();
}

bool IsRarVolume(const bedrock::FileDescriptor &file) {
  absl::StatusOr<RarArchive> rar = ReadRarVolume(file);
  return rar.ok() && rar->is_volume;
}

absl::StatusOr<Json> MemberJson(MemberReport &member, int depth,
                                const MeasureOptions &options,
                                HeldVolumes &held) {
  Json json = {{"size", member.size}};
  if (member.crc32.has_value()) {
    json["crc32"] = absl::StrFormat("%08x", *member.crc32);
  }
  json["blake3"] = member.blake3;
  json["type"] = member.type.name;
  json["kind"] = member.type.kind;
  if (member.archive.has_value()) {
    absl::StatusOr<bedrock::FileDescriptor> &file = *member.archive;
    if (!file.ok()) {
      json["archive"] = Failure(ReasonOf(file.status()), file.status());
    } else if (member.volume_set != 0 && member.type.name == "rar" &&
               IsRarVolume(*file)) {
      json["in_volume_set"] = true;
      held.Add({.set = member.volume_set,
                .size = member.size,
                .file = *std::move(file)});
    } else {
      ASSIGN_OR_RETURN(
          json["archive"],
          SurveyNested(std::array{&std::as_const(*file)}, depth + 1, options));
    }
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

// Adds the reports of members to the record of their block.
absl::Status AddMembers(std::vector<MemberReport> members, int depth,
                        const MeasureOptions &options, HeldVolumes &held,
                        Json &json) {
  for (MemberReport &member : members) {
    ASSIGN_OR_RETURN(Json one, MemberJson(member, depth, options, held));
    // Whatever was inside has to be read out of this block again.
    if (one.contains("archive") && Has(one["archive"], "retry")) {
      json["retry"] = true;
    }
    json["members"].push_back(std::move(one));
  }
  return absl::OkStatus();
}

void AddMoreMembers(uint64_t unopened, std::span<const MemberCount> more,
                    Json &json) {
  if (unopened > 0) json["unopened_members"] = unopened;
  if (more.empty()) return;
  json["more_members"] = Json::array();
  for (const MemberCount &count : more) {
    json["more_members"].push_back({{"type", count.type.name},
                                    {"kind", count.type.kind},
                                    {"size_bits", count.size_bits},
                                    {"members", count.members},
                                    {"bytes", count.bytes}});
  }
}

absl::StatusOr<Json> SurveyBlock(const bedrock::FileDescriptor &file,
                                 const absl::StatusOr<Block> &block, int depth,
                                 const MeasureOptions &options,
                                 HeldVolumes &held) {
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
  RETURN_IF_ERROR(
      AddMembers(std::move(report->members), depth, options, held, json));
  AddMoreMembers(report->unopened_members, report->more_members, json);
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
  // An earlier record that does not fit, as a version of this program with
  // other blocks wrote it, is not taken, and neither are those after it.
  absl::StatusOr<Json> Add(
      absl::FunctionRef<absl::StatusOr<Json>()> survey,
      absl::FunctionRef<bool(const Json &)> fits = [](const Json &) {
        return true;
      }) {
    Json record = callbacks_.find_block(count_);
    others_fit_ = others_fit_ && (record.is_null() || fits(record));
    return Take(others_fit_ ? std::move(record) : Json(), survey);
  }

  // Measures the next block, whether there is a record or not.
  absl::StatusOr<Json> AddAnew(
      absl::FunctionRef<absl::StatusOr<Json>()> survey) {
    return Take(Json(), survey);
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
  // Counts the next block, and measures it if `record` is null.
  absl::StatusOr<Json> Take(Json record,
                            absl::FunctionRef<absl::StatusOr<Json>()> survey) {
    size_t index = count_++;
    if (record.is_null()) {
      ASSIGN_OR_RETURN(record, survey());
      RETURN_IF_ERROR(callbacks_.on_block(index, record));
    }
    retry_ = retry_ || Has(record, "retry");
    all_read_ = all_read_ && record.contains("packed_blake3");
    if (!all_read_) return record;
    for (const Json &hash : record["packed_blake3"]) {
      UpdateWithText(content_, hash);
    }
    return record;
  }

  const bedrock::FileDescriptor &file_;
  const MeasureOptions &options_;
  SurveyCallbacks callbacks_;
  size_t count_ = 0;
  uint64_t unmeasured_ = 0;
  bool retry_ = false;
  bool others_fit_ = true;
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
                                     HeldVolumes &held,
                                     absl::StatusOr<Blake3> &hash) {
  auto add_range = [&](uint64_t begin, uint64_t end) {
    // It keeps the first error.
    if (hash.ok()) {
      Blake3 range;
      absl::Status status = HashRange(file, begin, end, *options.stop, range);
      if (status.ok()) {
        UpdateWithText(*hash, range.Hex());
      } else {
        hash = status;
      }
    }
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
    MeasureOptions rest = options;
    rest.spool.limit -= std::min(rest.spool.limit, held.bytes);
    ASSIGN_OR_RETURN(json, SurveyBlock(file, header->block, depth, rest, held));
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
  // One for all that is inside the outermost group.
  MemberAllowance allowance = options.limits;
  if (options.allowance == nullptr) options.allowance = &allowance;
  Json json = {{"streams", Json::array()}};
  absl::StatusOr<Blake3> hash = Blake3();
  HeldVolumes held;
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
                     SurveyZipMember(file, member, depth, options, held, hash));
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
  RETURN_IF_ERROR(SurveyHeldVolumes(held, depth, options, json));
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

// For each member, how many of the members come before the end of the rar
// archive that it is a volume of, or just before its own end if it is none.
std::vector<size_t> VolumeSetEnds(std::span<const ZipMember> members) {
  absl::flat_hash_map<uint64_t, size_t> last;
  for (size_t i = 0; i < members.size(); ++i) {
    if (members[i].volume_set != 0) last[members[i].volume_set] = i + 1;
  }
  std::vector<size_t> ends;
  for (size_t i = 0; i < members.size(); ++i) {
    uint64_t set = members[i].volume_set;
    ends.push_back(set == 0 ? i + 1 : last[set]);
  }
  return ends;
}

// How many of the members from `begin` on make the next group. `ends` is of
// VolumeSetEnds.
size_t GroupSize(std::span<const ZipMember> all, std::span<const size_t> ends,
                 size_t begin) {
  std::span<const ZipMember> members = all.subspan(begin);
  uint64_t packed = 0;
  size_t count = 0;
  while (count < std::min(members.size(), kMostGrouped) &&
         (count == 0 ||
          members[count].packed_size <= kMostGroupedBytes - packed)) {
    packed += std::min(members[count++].packed_size, kMostGroupedBytes);
  }
  // The volumes of one archive have to be in one group, whatever lies between
  // them. So many members are only in a file that is made to harm.
  constexpr size_t kMostVolumes = 20 * kMostGrouped;
  size_t end = begin + count;
  for (size_t i = begin; i < end; ++i) {
    end = std::min(std::max(end, ends[i]), begin + kMostVolumes);
  }
  return end - begin;
}

// Whether the record is of so many members.
bool HasMembers(const Json &group, size_t count) {
  auto streams = group.find("streams");
  return streams != group.end() &&
         streams->size() + NumberIn(group, "empty_streams") +
                 NumberIn(group, "unmeasured_blocks") ==
             count;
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
  std::vector<size_t> ends = VolumeSetEnds(archive->members);
  for (size_t begin = 0; begin < archive->members.size();) {
    std::span<const ZipMember> group =
        std::span(archive->members)
            .subspan(begin, GroupSize(archive->members, ends, begin));
    begin += group.size();
    RETURN_IF_ERROR(
        blocks
            .Add([&] { return SurveyZipGroup(file, group, depth, options); },
                 [&](const Json &record) {
                   return HasMembers(record, group.size());
                 })
            .status());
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

// The rar archives whose volumes do not all lie in one block, and the last
// block with a volume of each.
absl::flat_hash_map<uint64_t, size_t> SetsInSeveralBlocks(
    const Archive7z &archive) {
  absl::flat_hash_map<uint64_t, size_t> last;
  absl::flat_hash_set<uint64_t> spread;
  for (size_t i = 0; i < archive.blocks.size(); ++i) {
    if (!archive.blocks[i].ok()) continue;
    for (const Member &member : archive.blocks[i]->members) {
      if (member.volume_set == 0) continue;
      auto [found, is_new] = last.try_emplace(member.volume_set, i);
      if (!is_new && found->second != i) spread.insert(member.volume_set);
      found->second = i;
    }
  }
  absl::erase_if(last,
                 [&](const auto &set) { return !spread.contains(set.first); });
  return last;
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
    if (absl::IsOutOfRange(archive.status())) reason = "header too large";
    return Failure(reason, archive.status());
  }
  bool solid = false;
  bool encrypted = false;
  absl::flat_hash_map<uint64_t, size_t> spread = SetsInSeveralBlocks(*archive);
  HeldVolumes spread_volumes;
  Json spread_sets = Json::object();
  MemberAllowance spread_allowance = options.limits;
  // Unpacks the sets that have no volume after block `last`.
  auto survey_spread = [&](size_t last) -> absl::Status {
    MeasureOptions one = options;
    if (one.allowance == nullptr) one.allowance = &spread_allowance;
    HeldVolumes ready = spread_volumes.Extract(
        [&](uint64_t set) { return spread.at(set) <= last; });
    return SurveyHeldVolumes(ready, depth, one, spread_sets);
  };
  Blocks blocks(file, options, callbacks);
  for (size_t i = 0; i < archive->blocks.size(); ++i) {
    const absl::StatusOr<Block> &block = archive->blocks[i];
    bool has_spread = false;
    if (block.ok()) {
      solid = solid || block->members.size() > 1;
      encrypted =
          encrypted || absl::c_any_of(block->coders, [](const Coder &coder) {
            return coder.method == Method::kAes;
          });
      has_spread = absl::c_any_of(block->members, [&](const Member &member) {
        return spread.contains(member.volume_set);
      });
    }
    if (depth > 0 && !TakeBlock(*options.allowance,
                                block.ok() ? block->unpacked_size() : 0)) {
      blocks.PassOver();
      continue;
    }
    auto survey = [&]() -> absl::StatusOr<Json> {
      MeasureOptions one = options;
      // One for all that is inside the outermost block.
      MemberAllowance allowance = options.limits;
      if (one.allowance == nullptr) one.allowance = &allowance;
      one.spool.limit -= std::min(one.spool.limit, spread_volumes.bytes);
      HeldVolumes held;
      ASSIGN_OR_RETURN(Json json, SurveyBlock(file, block, depth, one, held));
      HeldVolumes others =
          held.Extract([&](uint64_t set) { return spread.contains(set); });
      for (HeldVolumes::Volume &volume : others.volumes) {
        spread_volumes.Add(std::move(volume));
      }
      RETURN_IF_ERROR(SurveyHeldVolumes(held, depth, one, json));
      return json;
    };
    // An earlier run's copies of the volumes are gone.
    RETURN_IF_ERROR(
        (has_spread ? blocks.AddAnew(survey) : blocks.Add(survey)).status());
    RETURN_IF_ERROR(survey_spread(i));
  }
  const ArchiveFacts &facts = archive->facts;
  Json json = ArchiveJson("7z", facts, archive->blocks.size(),
                          size - (facts.packed_end - facts.packed_begin));
  json["solid"] = solid;
  json["encrypted"] = encrypted;
  // The last blocks may have been passed over.
  RETURN_IF_ERROR(survey_spread(archive->blocks.size()));
  json.update(spread_sets);
  RETURN_IF_ERROR(blocks.Finish(facts, size, json));
  return json;
}

// The settings that members of a rar archive share, in the form of a coder.
Json RarCodersJson(const RarArchive &archive) {
  struct Totals {
    uint64_t members = 0;
    uint64_t packed = 0;
    uint64_t unpacked = 0;
  };
  absl::btree_map<std::pair<std::string, uint64_t>, Totals> settings;
  for (const RarMember &member : archive.members) {
    if (member.directory || member.unpacked_size == 0) continue;
    constexpr int kBest = 5;
    // Whatever a damaged header says, there are only a few.
    bool known = member.method >= 0 && member.method <= kBest;
    std::string method =
        member.method == 0
            ? absl::StrFormat("RAR %d stored", archive.format)
            : absl::StrFormat("RAR %d method %s%s", archive.format,
                              known ? absl::StrCat(member.method) : "unknown",
                              member.solid ? ", solid" : "");
    if (member.encrypted) absl::StrAppend(&method, ", encrypted");
    Totals &totals =
        settings[{method, member.method == 0 ? 0 : member.dictionary}];
    ++totals.members;
    totals.packed += member.packed_size;
    totals.unpacked += member.unpacked_size;
  }
  Json coders = Json::array();
  for (const auto &[setting, totals] : settings) {
    Json coder = {{"method", setting.first}};
    if (setting.second != 0) coder["dictionary"] = setting.second;
    coder["members"] = totals.members;
    coder["packed"] = totals.packed;
    coder["unpacked"] = totals.unpacked;
    coders.push_back(std::move(coder));
  }
  return coders;
}

// Why no reader can unpack the archive, by its headers; empty if they name no
// reason.
std::string_view ReasonNotToUnpack(const RarArchive &archive) {
  constexpr uint64_t kLargestDictionary = uint64_t{64} << 20;
  constexpr int kVersion7 = 70;
  for (const RarMember &member : archive.members) {
    if (member.directory) continue;
    if (member.version == kVersion7) return "RAR 7";
    if (member.dictionary > kLargestDictionary) {
      return "RAR dictionary over 64 MiB";
    }
    if (archive.has_metadata) return "RAR archive metadata";
    if (member.unknown_size) return "RAR member of unknown size";
  }
  return "";
}

// Whether it was packed by a version that no reader here can unpack.
bool IsOldMethod(const RarMember &member) {
  constexpr int kVersion3 = 29;
  return member.method != 0 && member.version < kVersion3;
}

// What a gzip file says of itself, and where its Deflate stream is, which ends
// before the CRC-32 and the size.
struct GzipHeader {
  uint8_t flags = 0;
  uint8_t extra_flags = 0;
  uint8_t system = 0;
  uint64_t end = 0;

  static constexpr uint64_t kTrailerBytes = 8;
};

absl::StatusOr<GzipHeader> ReadGzipHeader(const bedrock::FileDescriptor &file,
                                          uint64_t size) {
  constexpr size_t kFixedBytes = 10;
  constexpr uint8_t kHasCrc = 2;
  constexpr uint8_t kHasExtra = 4;
  constexpr uint8_t kHasName = 8;
  constexpr uint8_t kHasComment = 16;
  // Enough for any name; the extra field has at most as many.
  std::vector<uint8_t> front(
      static_cast<size_t>(std::min<uint64_t>(size, uint64_t{1} << 17)));
  FileSource source(file, 0, front.size());
  RETURN_IF_ERROR(ReadUpTo(source, front).status());
  if (front.size() < kFixedBytes) {
    return absl::DataLossError("A gzip header is cut");
  }
  GzipHeader header = {
      .flags = front[3], .extra_flags = front[8], .system = front[9]};
  size_t end = kFixedBytes;
  if ((header.flags & kHasExtra) != 0) {
    if (front.size() < end + 2) {
      return absl::DataLossError("A gzip header is cut");
    }
    end += size_t{2} + front[end] + size_t{front[end + 1]} * 256;
  }
  for (uint8_t text : {kHasName, kHasComment}) {
    if ((header.flags & text) == 0) continue;
    while (end < front.size() && front[end] != 0) ++end;
    ++end;
  }
  if ((header.flags & kHasCrc) != 0) end += 2;
  if (end > front.size() || size - end < GzipHeader::kTrailerBytes) {
    return absl::DataLossError("A gzip header is cut");
  }
  header.end = end;
  return header;
}

// The tar archive in a compressed file, for one reader.
class UnpackedTar : public ByteSource {
 public:
  // `size` bytes long. If `allowance` is not null, all it unpacks to is taken
  // from that. All must outlive the source.
  static absl::StatusOr<std::unique_ptr<UnpackedTar>> Create(
      const bedrock::FileDescriptor &file, uint64_t size,
      std::string_view program, MemberAllowance *absl_nullable allowance,
      const bedrock::TerminationFlag &stop) {
    std::unique_ptr<UnpackedTar> tar(new UnpackedTar(allowance));
    ASSIGN_OR_RETURN(
        tar->source_,
        UnpackingSource::Create(
            program, std::make_unique<FileSource>(file, 0, size), stop));
    if (program != "gzip") return tar;
    ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
    ASSIGN_OR_RETURN(tar->gzip_, ReadGzipHeader(file, size));
    // It reads the front of the file again, which was read just before, so not
    // from the disk.
    ASSIGN_OR_RETURN(tar->matcher_,
                     ZlibMatcher::Create(std::make_unique<FileSource>(
                                             file, tar->gzip_->end,
                                             size - tar->gzip_->end -
                                                 GzipHeader::kTrailerBytes),
                                         kMostRecompressed));
    ASSIGN_OR_RETURN(Clocks end, ReadClocks());
    tar->match_clocks_ += end - begin;
    return tar;
  }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    ASSIGN_OR_RETURN(size_t count, source_->Read(out));
    size_ += count;
    if (allowance_ != nullptr) {
      if (count > allowance_->bytes) {
        is_too_large_ = true;
        return absl::OutOfRangeError("It unpacks to too much");
      }
      allowance_->bytes -= count;
    }
    if (matcher_ != nullptr) {
      ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
      RETURN_IF_ERROR(matcher_->Update(out.first(count)));
      ASSIGN_OR_RETURN(Clocks end, ReadClocks());
      match_clocks_ += end - begin;
    }
    return count;
  }

  // What was not decoding so far.
  Clocks other_clocks() {
    Clocks clocks = source_->hash_clocks();
    clocks += match_clocks_;
    return clocks;
  }
  bool is_too_large() const { return is_too_large_; }

  // Adds what it knows once all is read, which `is_whole` says.
  absl::StatusOr<std::string> Finish(bool is_whole, Json &json) {
    if (gzip_.has_value()) {
      json["gzip"] = {{"flags", gzip_->flags},
                      {"extra_flags", gzip_->extra_flags},
                      {"system", gzip_->system}};
    }
    json["tar_bytes"] = size_;
    if (matcher_ != nullptr && is_whole) {
      ASSIGN_OR_RETURN(ZlibMatch match, matcher_->Finish());
      json["zlib"] = ZlibJson(match);
    }
    matcher_.reset();
    ASSIGN_OR_RETURN(std::string hash, source_->HashPacked());
    if (is_whole && source_->bytes_after_end() > 0) {
      json["packed_after_end"] = source_->bytes_after_end();
    }
    return hash;
  }

 private:
  explicit UnpackedTar(MemberAllowance *absl_nullable allowance)
      : allowance_(allowance) {}

  MemberAllowance *absl_nullable allowance_;
  std::unique_ptr<UnpackingSource> source_;
  std::optional<GzipHeader> gzip_;
  std::unique_ptr<ZlibMatcher> matcher_;
  Clocks match_clocks_;
  uint64_t size_ = 0;
  bool is_too_large_ = false;
};

// Unpacks a rar or tar archive from front to back into the record of its one
// block.
class StreamSurvey {
 public:
  // `rar` is null for a tar archive, whose `compression` is empty if it has
  // none. `options` must have an allowance. All must outlive it.
  StreamSurvey(Volumes volumes, uint64_t size, std::string_view compression,
               const RarArchive *absl_nullable rar, int depth,
               const MeasureOptions &options)
      : volumes_(volumes),
        rar_(rar),
        depth_(depth),
        options_(options),
        scanner_({}, options.spool, *options.allowance),
        buffer_(kReadSize),
        size_(size),
        compression_(compression) {}

  // The error is kCancelled.
  absl::StatusOr<Json> Run() {
    json_ = {
        {"method", rar_ != nullptr ? absl::StrFormat("RAR %d", rar_->format)
                   : compression_.empty() ? "tar"
                                          : absl::StrCat(compression_, " tar")},
        {"members", Json::array()}};
    if (std::string_view reason =
            rar_ == nullptr ? "" : ReasonNotToUnpack(*rar_);
        !reason.empty()) {
      // Its files are not even read, so that another program may do that once.
      Finish(absl::OkStatus());
      json_.update(Failure(
          reason, absl::UnimplementedError("libarchive cannot unpack it")));
      return std::move(json_);
    }
    absl::Status end = absl::OkStatus();
    std::optional<std::vector<std::string>> hashes = std::vector<std::string>();
    std::vector<RarArchive::Run> runs = {RarArchive::Run()};
    if (rar_ != nullptr && !IsRar4()) runs = rar_->runs;
    for (size_t i = 0; i < runs.size(); ++i) {
      bool is_last = i + 1 == runs.size();
      size_t next = is_last ? volumes_.size() : runs[i + 1].volume;
      size_t members_end = 0;
      if (rar_ != nullptr) {
        members_end = is_last ? rar_->members.size() : runs[i + 1].member;
      }
      absl::Status status =
          ReadRun(volumes_.subspan(runs[i].volume, next - runs[i].volume),
                  members_end, hashes);
      if (absl::IsCancelled(status)) return status;
      end.Update(status);
    }
    RETURN_IF_ERROR(SurveyHeldVolumes(held_, depth_, options_, json_));
    if (hashes.has_value()) json_["packed_blake3"] = *std::move(hashes);
    Finish(end);
    return std::move(json_);
  }

 private:
  static constexpr size_t kReadSize = size_t{1} << 18;

  // What `call` returns, whose time counts as decoding, but for the hashes and
  // the like.
  template <typename Call>
  auto Timed(Call call) {
    absl::StatusOr<Clocks> begin = ReadClocks();
    Clocks other_begin = OtherClocks();
    auto result = call();
    absl::StatusOr<Clocks> end = ReadClocks();
    if (begin.ok() && end.ok()) {
      decode_ += *end - *begin - (OtherClocks() - other_begin);
    }
    return result;
  }

  Clocks OtherClocks() {
    Clocks clocks = other_clocks_;
    if (reader_ != nullptr) clocks += reader_->hash_clocks();
    if (unpacked_tar_ != nullptr) clocks += unpacked_tar_->other_clocks();
    return clocks;
  }

  // Makes the reader of these volumes, which unpacks their beginning.
  absl::Status OpenReader(Volumes volumes) {
    // What the one before it took stays counted.
    if (reader_ != nullptr) other_clocks_ += reader_->hash_clocks();
    reader_.reset();
    if (IsRar4()) {
      reader_ = std::make_unique<Rar4Reader>(volumes, *rar_, *options_.stop);
      return absl::OkStatus();
    }
    if (compression_.empty()) {
      ASSIGN_OR_RETURN(reader_, LibarchiveReader::Create(
                                    volumes,
                                    rar_ == nullptr ? StreamFormat::kTar
                                                    : StreamFormat::kRar,
                                    *options_.stop));
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(
        unpacked_tar_,
        UnpackedTar::Create(*volumes.front(), size_, compression_,
                            depth_ > 0 ? options_.allowance : nullptr,
                            *options_.stop));
    ASSIGN_OR_RETURN(
        reader_, LibarchiveReader::Create(*unpacked_tar_, StreamFormat::kTar,
                                          *options_.stop));
    return absl::OkStatus();
  }

  // It has a reader of its own, which needs no runs.
  bool IsRar4() const { return rar_ != nullptr && rar_->format == 4; }

  // Why this member, or all if it is null, could not be read. Only what is
  // stored shows by itself that it is damaged. For the rest that is the word of
  // a decoder, which can be wrong: libarchive's was, of good archives.
  std::string_view ReasonFor(const RarMember *absl_nullable member,
                             const absl::Status &status) const {
    bool is_stored = member != nullptr && member->method == 0 && IsRar4();
    if (rar_ != nullptr && absl::IsDataLoss(status) && !is_stored) {
      return "could not decode";
    }
    return ReasonOf(status);
  }

  // Reads these volumes, whose members end before `members_end`, and adds their
  // hashes. If it cannot, there are none. An error but kCancelled is why not
  // all members were read.
  absl::Status ReadRun(Volumes volumes, size_t members_end,
                       std::optional<std::vector<std::string>> &hashes) {
    absl::Status opened = Timed([&] { return OpenReader(volumes); });
    absl::Status end = opened;
    if (end.ok()) end = ReadMembers();
    if (absl::IsCancelled(end)) return end;
    if (rar_ != nullptr) {
      // libarchive also takes some damage for the end.
      uint64_t left = 0;
      for (; index_ < members_end; ++index_) {
        const RarMember &member = rar_->members[index_];
        if (!member.directory && member.unpacked_size > 0) ++left;
      }
      if (left > 0) {
        failed_["not reached"] += left;
        end.Update(absl::DataLossError("The archive seemed to end too early"));
      }
      index_ = members_end;
    }
    if (!opened.ok()) {
      hashes.reset();
      return opened;
    }
    // For a compressed archive, that unpacks what is behind the last member.
    absl::StatusOr<std::vector<std::string>> more =
        compression_.empty() ? reader_->HashVolumes()
                             : Timed([&] { return reader_->HashVolumes(); });
    if (absl::IsCancelled(more.status())) return more.status();
    end.Update(more.status());
    if (unpacked_tar_ != nullptr) {
      // That was of the tar archive.
      if (more.ok()) json_["unpacked_blake3"] = more->front();
      absl::StatusOr<std::string> packed =
          unpacked_tar_->Finish(more.ok(), json_);
      if (absl::IsCancelled(packed.status())) return packed.status();
      end.Update(packed.status());
      // The file was read, whatever it unpacks to.
      if (packed.ok()) {
        more = std::vector<std::string>{*std::move(packed)};
      } else {
        more = packed.status();
      }
    }
    if (more.ok()) {
      if (hashes.has_value()) {
        absl::c_move(*more, std::back_inserter(*hashes));
      }
    } else {
      // `end` has the error.
      hashes.reset();
    }
    if (rar_ == nullptr && end.ok() && reader_->bytes_after_end() > 0) {
      json_["bytes_after_end"] = reader_->bytes_after_end();
    }
    return end;
  }

  // Whether so much may be unpacked. The holes of a sparse file are in no
  // byte of the archive, so they are taken from the allowance.
  bool TakeMember(const StreamEntry &entry) {
    if (entry.hole_bytes > options_.allowance->bytes) return false;
    options_.allowance->bytes -= entry.hole_bytes;
    return true;
  }

  // OK if it came to the end of the archive.
  absl::Status ReadMembers() {
    bool header_failed = false;
    while (true) {
      absl::StatusOr<std::optional<StreamEntry>> entry =
          Timed([&] { return reader_->Next(); });
      if (absl::IsCancelled(entry.status())) return entry.status();
      if (!entry.ok()) {
        // It might give the same error for ever.
        if (!reader_->can_go_on() || header_failed) return entry.status();
        header_failed = true;
        ++failed_[ReasonFor(nullptr, entry.status())];
        ++index_;
        continue;
      }
      header_failed = false;
      if (!entry->has_value()) return absl::OkStatus();
      const StreamEntry &member = **entry;
      const RarMember *found = nullptr;
      if (rar_ != nullptr && index_ < rar_->members.size()) {
        found = &rar_->members[index_];
      }
      ++index_;
      std::u16string name(member.name.begin(), member.name.end());
      AddFacts(member, name);
      if (!member.regular || member.size == 0) continue;
      if (!TakeMember(member)) {
        ++failed_["sparse and too large"];
        continue;
      }
      absl::Status status = ReadMember(member, name, found);
      if (absl::IsCancelled(status)) return status;
      if (status.ok()) continue;
      bool encrypted = found != nullptr && found->encrypted;
      ++failed_[encrypted ? "encrypted" : ReasonFor(found, status)];
      if (!reader_->can_go_on()) return status;
    }
  }

  // kCancelled ends all; another error is why the member was not measured.
  absl::Status ReadMember(const StreamEntry &entry, std::u16string_view name,
                          const RarMember *absl_nullable found) {
    // libarchive would unpack some of them as if they were not, and stop at the
    // nonsense. Without a read, it passes over them.
    // Its own mark is also on the member after one that several volumes share.
    if (found != nullptr && found->encrypted) {
      return absl::UnimplementedError("Encrypted");
    }
    if (found != nullptr && IsOldMethod(*found)) {
      return absl::UnimplementedError("A method of RAR 2 or before");
    }
    std::array<Member, 1> members = {Member{.size = entry.size,
                                            .crc32 = {},
                                            .name_end = NameEnd(name),
                                            .volume_set = VolumeSet(name)}};
    if (found != nullptr && found->unpacked_size == entry.size) {
      members[0].crc32 = found->crc32;
    }
    scanner_.Begin(members, held_.bytes);
    uint64_t done = 0;
    while (true) {
      if (options_.stop->IsSet()) {
        return absl::CancelledError("Stopped by a signal");
      }
      absl::StatusOr<size_t> count =
          Timed([&] { return reader_->Read(buffer_); });
      if (!count.ok()) return count.status();
      if (*count == 0) break;
      done += *count;
      if (absl::Status status =
              scanner_.Update(std::span(buffer_).first(*count));
          !status.ok()) {
        return status;
      }
    }
    if (done != entry.size) {
      return absl::DataLossError("A member is not as long as its header says");
    }
    ++members_;
    unpacked_ += done;
    RETURN_IF_ERROR(
        AddMembers(scanner_.TakeReports(), depth_, options_, held_, json_));
    return absl::OkStatus();
  }

  void AddFacts(const StreamEntry &entry, const std::u16string &name) {
    ++facts_.files;
    if (entry.directory) ++facts_.directories;
    if (entry.link) ++links_;
    if (entry.regular && entry.size == 0) ++facts_.empty_files;
    if (entry.modification_time) ++facts_.with_modification_time;
    if (entry.attributes) ++facts_.with_attributes;
    if (IsUnsafeName(name)) ++facts_.unsafe_names;
    if (!names_.insert(absl::HashOf(name)).second) ++facts_.duplicate_names;
  }

  void Finish(const absl::Status &end) {
    json_["member_count"] = members_;
    if (links_ > 0) json_["links"] = links_;
    json_["unpacked"] = unpacked_;
    json_["packed"] = rar_ != nullptr        ? rar_->packed_bytes
                      : compression_.empty() ? unpacked_
                                             : size_;
    json_["checked"] = scanner_.checked_bytes();
    json_["decode_cpu_seconds"] = Seconds(decode_.cpu);
    json_["decode_wall_seconds"] = Seconds(decode_.wall);
    if (rar_ != nullptr) {
      uint64_t dictionary = 0;
      for (const RarMember &member : rar_->members) {
        if (member.method != 0) {
          dictionary = std::max(dictionary, member.dictionary);
        }
      }
      json_["decoder_memory"] = dictionary;
      json_["coders"] = RarCodersJson(*rar_);
    } else {
      json_["facts"] = {
          {"files", facts_.files},
          {"empty_files", facts_.empty_files},
          {"directories", facts_.directories},
          {"with_modification_time", facts_.with_modification_time},
          {"with_attributes", facts_.with_attributes},
          {"duplicate_names", facts_.duplicate_names},
          {"unsafe_names", facts_.unsafe_names}};
    }
    AddMoreMembers(scanner_.unopened(), scanner_.TakeMoreMembers(), json_);
    if (!end.ok()) {
      bool is_too_large =
          unpacked_tar_ != nullptr && unpacked_tar_->is_too_large();
      json_.update(Failure(
          is_too_large ? "unpacks to too much" : ReasonFor(nullptr, end), end));
    }
    for (const auto &[reason, count] : failed_) {
      json_["failed_members"][reason] = count;
      // Another run may have more memory.
      if (reason == "memory") json_["retry"] = true;
    }
  }

  Volumes volumes_;
  const RarArchive *absl_nullable rar_;
  int depth_;
  const MeasureOptions &options_;
  MemberScanner scanner_;
  std::vector<uint8_t> buffer_;
  // Before the reader, which reads it.
  std::unique_ptr<UnpackedTar> unpacked_tar_;
  // What earlier readers took for their hashes.
  Clocks other_clocks_;
  std::unique_ptr<StreamReader> reader_;
  HeldVolumes held_;
  Json json_;
  // Of the members seen, those that failed too.
  size_t index_ = 0;
  ArchiveFacts facts_;
  absl::flat_hash_set<size_t> names_;
  uint64_t members_ = 0;
  uint64_t links_ = 0;
  uint64_t unpacked_ = 0;
  uint64_t size_;
  std::string_view compression_;
  absl::btree_map<std::string, uint64_t> failed_;
  Clocks decode_;
};

// The archive's record of a rar or tar archive, from that of its block. A tar
// archive may be in a file of this `compression`.
absl::StatusOr<Json> SurveyStream(Volumes volumes, uint64_t size,
                                  std::string_view compression,
                                  const RarArchive *absl_nullable rar,
                                  int depth, const MeasureOptions &options,
                                  SurveyCallbacks callbacks) {
  Blocks blocks(*volumes.front(), options, callbacks);
  uint64_t unpacked = size;
  if (rar != nullptr) {
    unpacked = 0;
    for (const RarMember &member : rar->members) {
      unpacked = std::max(unpacked, unpacked + member.unpacked_size);
    }
  }
  Json block = Json::object();
  if (depth > 0 && !TakeBlock(*options.allowance, unpacked)) {
    blocks.PassOver();
  } else {
    ASSIGN_OR_RETURN(block, blocks.Add([&]() -> absl::StatusOr<Json> {
      MemberAllowance allowance = options.limits;
      MeasureOptions one = options;
      if (one.allowance == nullptr) one.allowance = &allowance;
      return StreamSurvey(volumes, size, compression, rar, depth, one).Run();
    }));
  }
  ArchiveFacts facts;
  uint64_t packed = 0;
  if (rar != nullptr) {
    facts = rar->facts;
    packed = rar->packed_bytes;
  } else {
    Json counted = block.value("facts", Json::object());
    facts.files = NumberIn(counted, "files");
    facts.empty_files = NumberIn(counted, "empty_files");
    facts.directories = NumberIn(counted, "directories");
    facts.with_modification_time = NumberIn(counted, "with_modification_time");
    facts.with_attributes = NumberIn(counted, "with_attributes");
    facts.duplicate_names = NumberIn(counted, "duplicate_names");
    facts.unsafe_names = NumberIn(counted, "unsafe_names");
    // If it was passed over, nobody knows what of it is headers.
    packed = block.contains("packed") ? NumberIn(block, "packed") : size;
  }
  Json json = ArchiveJson(rar == nullptr ? "tar" : "rar", facts, 1,
                          size - std::min(size, packed));
  if (!compression.empty()) json["compression"] = compression;
  if (rar != nullptr) {
    json["solid"] = rar->solid;
    json["encrypted"] = absl::c_any_of(
        rar->members, [](const RarMember &member) { return member.encrypted; });
    json["version"] = rar->format;
    json["volumes"] = volumes.size();
    json["recovery_record"] = rar->has_recovery_record;
    json["locked"] = rar->locked;
  }
  // The block's hashes are of the files whole.
  facts.packed_begin = 0;
  facts.packed_end = size;
  RETURN_IF_ERROR(blocks.Finish(facts, size, json));
  return json;
}

absl::StatusOr<Json> SurveyRar(Volumes given, uint64_t size, int depth,
                               const MeasureOptions &options,
                               SurveyCallbacks callbacks) {
  std::vector<const bedrock::FileDescriptor *> volumes(given.begin(),
                                                       given.end());
  absl::Status status = absl::OkStatus();
  if (volumes.size() > 1) status = OrderRarVolumes(volumes);
  absl::StatusOr<RarArchive> archive =
      status.ok() ? ReadRarArchive(volumes) : status;
  if (!archive.ok()) {
    return Failure(absl::IsNotFound(archive.status())
                       ? kNotAllVolumes
                       : ReasonOf(archive.status()),
                   archive.status());
  }
  if (archive->is_volume &&
      (!archive->is_first_volume || archive->more_volumes)) {
    Json json = Failure(kNotAllVolumes,
                        absl::NotFoundError("A volume is not in the set"));
    json["first_volume"] = archive->is_first_volume;
    return json;
  }
  return SurveyStream(volumes, size, "", &*archive, depth, options, callbacks);
}

absl::StatusOr<Json> Survey(Volumes volumes, int depth,
                            const MeasureOptions &options,
                            SurveyCallbacks callbacks) {
  uint64_t size = 0;
  uint64_t first_size = 0;
  for (const bedrock::FileDescriptor *volume : volumes) {
    absl::StatusOr<struct stat> stat = bedrock::syscalls::fstat(*volume);
    if (!stat.ok()) return Failure(ReasonOf(stat.status()), stat.status());
    size += static_cast<uint64_t>(stat->st_size);
    if (volume == volumes.front()) first_size = size;
  }
  const bedrock::FileDescriptor &file = *volumes.front();
  std::array<uint8_t, kContentTypeBytes> bytes{};
  FileSource source(file, 0, std::min<uint64_t>(first_size, bytes.size()));
  absl::StatusOr<size_t> count = ReadUpTo(source, bytes);
  if (!count.ok()) return Failure(ReasonOf(count.status()), count.status());
  ContentType content = ContentTypeOf(std::span(bytes).first(*count));
  std::string_view type = content.name;
  if (type == "rar") return SurveyRar(volumes, size, depth, options, callbacks);
  if (volumes.size() > 1) {
    return Failure("unsupported",
                   absl::UnimplementedError("Volumes that are not of rar"));
  }
  if (type == "7z") return Survey7z(file, size, depth, options, callbacks);
  if (type == "tar") {
    return SurveyStream(volumes, size, "", nullptr, depth, options, callbacks);
  }
  if (content.kind == "stream") {
    ASSIGN_OR_RETURN(
        std::unique_ptr<UnpackingSource> unpacked,
        UnpackingSource::Create(content.name,
                                std::make_unique<FileSource>(file, 0, size),
                                *options.stop));
    absl::StatusOr<bool> is_tar = IsTar(*unpacked);
    if (absl::IsCancelled(is_tar.status())) return is_tar.status();
    if (!is_tar.ok())
      return Failure(ReasonOf(is_tar.status()), is_tar.status());
    if (!*is_tar) {
      return Failure("compressed, but no tar archive",
                     absl::UnimplementedError("It does not begin with one"));
    }
    return SurveyStream(volumes, size, type, nullptr, depth, options,
                        callbacks);
  }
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
  return Survey(std::array{&file}, 0, options, callbacks);
}

absl::StatusOr<Json> SurveyVolumes(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
    const MeasureOptions &options, SurveyCallbacks callbacks) {
  return Survey(volumes, 0, options, callbacks);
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
