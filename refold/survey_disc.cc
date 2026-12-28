// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/survey_disc.h"

#include <fcntl.h>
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
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/escape.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/byte_source.h"
#include "refold/cd_image_scanner.h"
#include "refold/cd_sector.h"
#include "refold/cd_sheet.h"
#include "refold/content_type.h"
#include "refold/core/bytes.h"
#include "refold/disc_set.h"
#include "refold/hash.h"
#include "refold/measure.h"
#include "refold/subchannel_codec.h"
#include "refold/survey.h"
#include "refold/wave_file.h"

namespace refold {
namespace {

constexpr size_t kBufferBytes = size_t{1} << 18;
constexpr uint64_t kSectorWithSubchannels = 2448;
// Far more than the longest sheet has.
constexpr uint64_t kMostSheetBytes = uint64_t{1} << 20;

bool HasExtension(std::string_view name,
                  std::span<const std::string_view> extensions) {
  return absl::c_any_of(extensions, [&](std::string_view extension) {
    return absl::EndsWithIgnoreCase(name, extension);
  });
}

bool IsSheet(std::string_view name) {
  constexpr std::array<std::string_view, 3> kSheets = {".cue", ".gdi", ".ccd"};
  return HasExtension(name, kSheets);
}

bool IsImage(std::string_view name) {
  constexpr std::array<std::string_view, 2> kImages = {".bin", ".img"};
  return HasExtension(name, kImages);
}

// What the sheets say of a file.
enum class Contents : uint8_t {
  kNotSaid,
  kRawSectors,
  kSectorsWithSubchannels,
  kAudioFile,
  kOther,
};

class FileBytes : public Bytes {
 public:
  FileBytes(const bedrock::FileDescriptor &file, uint64_t size)
      : file_(file), size_(size) {}

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    FileSource source(file_, offset, out.size());
    return ReadUpTo(source, out).status();
  }

 private:
  const bedrock::FileDescriptor &file_;
  uint64_t size_;
};

// Passes on what it reads, and hashes it.
class HashingSource : public ByteSource {
 public:
  HashingSource(ByteSource &source, const bedrock::TerminationFlag &stop)
      : source_(source), stop_(stop) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (stop_.IsSet()) return absl::CancelledError("Stopped by a signal");
    ASSIGN_OR_RETURN(size_t count, source_.Read(out));
    std::span<const uint8_t> data = out.first(count);
    hash_.Update(data);
    data = data.first(std::min(count, kContentTypeBytes - front_.size()));
    front_.insert(front_.end(), data.begin(), data.end());
    return count;
  }

  std::string Hex() const { return hash_.Hex(); }
  // The first bytes, as many as ContentTypeOf looks at.
  std::span<const uint8_t> front() const { return front_; }

 private:
  ByteSource &source_;
  const bedrock::TerminationFlag &stop_;
  Blake3 hash_;
  std::vector<uint8_t> front_;
};

std::string_view TypeName(CdSheet::TrackType type) {
  switch (type) {
    case CdSheet::TrackType::kAudio:
      return "audio";
    case CdSheet::TrackType::kCdg:
      return "CD+G";
    case CdSheet::TrackType::kMode1:
      return "mode 1";
    case CdSheet::TrackType::kMode2:
      return "mode 2";
    case CdSheet::TrackType::kCdi:
      return "CD-i";
    case CdSheet::TrackType::kData:
      return "data";
  }
}

absl::StatusOr<DiscSheet> ReadSheet(const SurveyedDiscFile &file,
                                    uint64_t size) {
  if (size > kMostSheetBytes) {
    return absl::InvalidArgumentError("too long for a sheet");
  }
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  FileSource source(*file.file, 0, size);
  RETURN_IF_ERROR(ReadUpTo(source, bytes).status());
  return ParseDiscSheet(file.name, std::string(bytes.begin(), bytes.end()));
}

// The names of the files for a sheet in `directory`. Of several with one name,
// but for its case, only those in that directory keep it.
std::vector<std::string> NamesFor(std::string_view directory,
                                  std::span<const SurveyedDiscFile> files) {
  absl::flat_hash_set<std::string> own;
  for (const SurveyedDiscFile &file : files) {
    if (file.directory == directory)
      own.insert(absl::AsciiStrToLower(file.name));
  }
  std::vector<std::string> names;
  for (const SurveyedDiscFile &file : files) {
    bool is_other = file.directory != directory &&
                    own.contains(absl::AsciiStrToLower(file.name));
    names.push_back(is_other ? "" : file.name);
  }
  return names;
}

// The record of a sheet. Adds what it says of the files to `contents`.
absl::StatusOr<Json> SheetJson(const DiscSheet &disc,
                               std::span<const std::string> names,
                               std::vector<Contents> &contents) {
  const CdSheet &sheet = disc.sheet;
  ASSIGN_OR_RETURN(std::vector<std::optional<size_t>> found,
                   FindDiscFiles(sheet, names));
  for (std::optional<size_t> place : found) {
    if (place.has_value() && absl::c_count(names, names[*place]) > 1) {
      return absl::InvalidArgumentError("two files have a name in the sheet");
    }
  }
  absl::btree_map<std::string, uint64_t> tracks;
  uint32_t sessions = 0;
  uint64_t gap_sectors = 0;
  // Of the tracks in it: the bytes of a sector, 0 if they differ.
  std::vector<std::optional<uint64_t>> sector_bytes(sheet.files.size());
  for (const CdSheet::Track &track : sheet.tracks) {
    ++tracks[absl::StrCat(TypeName(track.type), ", ", track.sector_bytes)];
    sessions = std::max(sessions, track.session);
    gap_sectors += track.pregap + track.postgap;
    for (const CdSheet::Index &index : track.indexes) {
      std::optional<uint64_t> &one = sector_bytes[index.file];
      one = one.value_or(track.sector_bytes) == track.sector_bytes
                ? track.sector_bytes
                : 0;
    }
  }
  bool has_subchannels = false;
  if (disc.subchannel_name.has_value()) {
    ASSIGN_OR_RETURN(std::optional<size_t> place,
                     FindDiscFile(*disc.subchannel_name, names));
    has_subchannels = place.has_value();
  }
  uint64_t missing = 0;
  uint64_t audio_files = 0;
  for (size_t i = 0; i < sheet.files.size(); ++i) {
    bool is_audio = sheet.files[i].kind == CdSheet::FileKind::kAudioFile;
    if (is_audio) ++audio_files;
    std::optional<size_t> place = found[i];
    if (!place.has_value()) {
      ++missing;
      continue;
    }
    Contents &one = contents[*place];
    // If two sheets do not agree, the first is taken.
    if (one != Contents::kNotSaid) continue;
    if (is_audio) {
      one = Contents::kAudioFile;
    } else if (sector_bytes[i] == kCdSectorBytes) {
      one = Contents::kRawSectors;
    } else if (sector_bytes[i] == kSectorWithSubchannels) {
      one = Contents::kSectorsWithSubchannels;
    } else {
      one = Contents::kOther;
    }
  }
  return Json{{"files", sheet.files.size()},
              {"audio_files", audio_files},
              {"missing_files", missing},
              {"subchannel_file", has_subchannels},
              {"sessions", sessions},
              {"gap_sectors", gap_sectors},
              {"tracks", tracks}};
}

// Reads the source to its end and counts the sectors in the `samples`, if
// there are any, or else in all of it, if it is to be scanned.
absl::Status Scan(ByteSource &source, Contents contents,
                  std::optional<WaveSamples> samples, uint64_t size,
                  std::string_view name, Json &json) {
  std::vector<uint8_t> buffer(kBufferBytes);
  std::optional<CdImageScanner> scanner;
  absl::Status scanned = absl::OkStatus();
  WaveSamples place = samples.value_or(WaveSamples{.offset = 0, .size = size});
  uint64_t offset = 0;
  while (true) {
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(source, buffer));
    if (count == 0) break;
    std::span<const uint8_t> data = std::span(buffer).first(count);
    if (offset == 0 && size >= kCdSectorBytes &&
        (samples.has_value() || contents == Contents::kRawSectors ||
         // Sheets can be wrong, and the sync pattern cannot.
         ContentTypeOf(data).name == "cd sectors" ||
         (contents == Contents::kNotSaid &&
          MayBeRawCdImage(data, size, name)))) {
      scanner.emplace();
    }
    uint64_t begin = std::clamp(place.offset, offset, offset + count);
    uint64_t end =
        std::clamp(place.offset + place.size, offset, offset + count);
    if (scanner.has_value() && scanned.ok()) {
      scanned = scanner->Update(data.subspan(begin - offset, end - begin));
    }
    offset += count;
  }
  if (!scanner.has_value()) {
    if (size > 0 && size % kSectorWithSubchannels == 0 &&
        (contents == Contents::kSectorsWithSubchannels ||
         (contents == Contents::kNotSaid && IsImage(name)))) {
      json["may_have_subchannels"] = true;
    }
    return absl::OkStatus();
  }
  absl::StatusOr<CdImageCounts> counts =
      scanned.ok() ? scanner->Finish() : scanned;
  json["cd_image"] =
      counts.ok() ? CdImageJson(*counts) : FailureRecord(counts.status());
  return absl::OkStatus();
}

// How long the file is as refold's subchannel data, if the source could be
// read to its end.
absl::StatusOr<Json> SubchannelJson(ByteSource &source, uint64_t size,
                                    const MeasureOptions &options) {
  auto pack = [&]() -> absl::StatusOr<uint64_t> {
    if (size > options.spool.limit) {
      return absl::OutOfRangeError("The subchannel data is too large to copy");
    }
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor out,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, options.spool.directory,
                                  O_TMPFILE | O_RDWR, 0600));
    return WriteSubchannel(source, size, out);
  };
  absl::StatusOr<uint64_t> packed = pack();
  // What is left still has to be hashed. If it was the source that failed, it
  // fails again.
  std::vector<uint8_t> buffer(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, source.Read(buffer));
    if (count == 0) break;
  }
  return packed.ok() ? Json{{"packed", *packed}}
                     : FailureRecord(packed.status());
}

absl::StatusOr<Json> FileJson(const SurveyedDiscFile &file, uint64_t size,
                              Contents contents,
                              const MeasureOptions &options) {
  Json json = {{"size", size}};
  FileSource raw(*file.file, 0, size);
  HashingSource source(raw, *options.stop);
  if (size > 0 && absl::EndsWithIgnoreCase(file.name, ".sub")) {
    ASSIGN_OR_RETURN(json["subchannel"], SubchannelJson(source, size, options));
  } else {
    // This reads the file's headers, which are read again. The sheet may call a
    // WAVE file sectors, or sectors a WAVE file.
    ASSIGN_OR_RETURN(std::optional<WaveSamples> samples,
                     FindCdSamples(FileBytes(*file.file, size)));
    if (samples.has_value()) {
      json["samples"] = {{"offset", samples->offset}, {"size", samples->size}};
    } else if (contents == Contents::kAudioFile) {
      contents = Contents::kNotSaid;
    }
    RETURN_IF_ERROR(Scan(source, contents, samples, size, file.name, json));
  }
  for (std::string_view part : {"subchannel", "cd_image"}) {
    if (json.contains(part) && Has(json[part], "retry")) json["retry"] = true;
  }
  ContentType type = ContentTypeOf(source.front());
  json["blake3"] = source.Hex();
  json["type"] = type.name;
  json["kind"] = type.kind;
  return json;
}

}  // namespace

bool IsNamedLikeDiscFile(std::string_view name) {
  return IsSheet(name) || IsImage(name) ||
         absl::EndsWithIgnoreCase(name, ".iso");
}

absl::StatusOr<Json> SurveyDisc(std::span<const SurveyedDiscFile> files,
                                const MeasureOptions &options,
                                SurveyCallbacks callbacks) {
  Json json = {{"format", kLooseFormat},
               {"files", files.size()},
               {"sheets", Json::array()}};
  std::vector<uint64_t> sizes;
  for (const SurveyedDiscFile &file : files) {
    absl::StatusOr<struct stat> stat = bedrock::syscalls::fstat(*file.file);
    if (!stat.ok()) {
      json.update(FailureRecord(stat.status()));
      return json;
    }
    sizes.push_back(static_cast<uint64_t>(stat->st_size));
  }

  // All of them before any image, which they say how to read.
  std::vector<Contents> contents(files.size(), Contents::kNotSaid);
  bool retry = false;
  for (size_t i = 0; i < files.size(); ++i) {
    if (!IsSheet(files[i].name)) continue;
    absl::StatusOr<DiscSheet> sheet = ReadSheet(files[i], sizes[i]);
    absl::StatusOr<Json> one =
        sheet.ok()
            ? SheetJson(*sheet, NamesFor(files[i].directory, files), contents)
            : sheet.status();
    if (!one.ok()) {
      one = FailureRecord(one.status());
      if (sheet.ok() || absl::IsInvalidArgument(sheet.status())) {
        (*one)["reason"] =
            sheet.ok() ? "names that fit several files" : "not understood";
      }
    }
    std::string_view name = files[i].name;
    (*one)["type"] = absl::AsciiStrToLower(name.substr(name.size() - 3));
    retry = retry || Has(*one, "retry");
    json["sheets"].push_back(*std::move(one));
  }

  if (retry) {
    json["retry"] = true;
    return json;
  }

  Blake3 content;
  bool all_read = true;
  for (size_t i = 0; i < files.size(); ++i) {
    std::string name = bedrock::EscapeBytes(files[i].name);
    Json record = callbacks.find_block(i);
    // The files that are given may be others than in the earlier run.
    if (record.is_null() || record.value("loose_file", "") != name ||
        NumberIn(record, "size") != sizes[i]) {
      record = {{"loose_file", name}, {"size", sizes[i]}};
      absl::StatusOr<Json> read =
          FileJson(files[i], sizes[i], contents[i], options);
      if (absl::IsCancelled(read.status())) return read.status();
      record.update(read.ok() ? *read : FailureRecord(read.status()));
      RETURN_IF_ERROR(callbacks.on_block(i, record));
    }
    retry = retry || Has(record, "retry");
    all_read = all_read && record.contains("blake3");
    if (all_read) {
      std::string hash = record["blake3"].get<std::string>();
      content.Update(bedrock::BlobOf(hash));
    }
  }
  if (retry) json["retry"] = true;
  if (all_read) json["content_id"] = content.Hex();
  return json;
}

}  // namespace refold
