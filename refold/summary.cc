// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/summary.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "refold/cd_sector.h"
#include "refold/survey.h"

namespace refold {
namespace {

constexpr double kMebibyte = 1 << 20;

std::string TextIn(const Json &object, std::string_view field) {
  auto found = object.find(field);
  return found != object.end() && found->is_string() ? found->get<std::string>()
                                                     : "";
}

std::string Mebibytes(uint64_t bytes) {
  return absl::StrFormat("%.1f", static_cast<double>(bytes) / kMebibyte);
}

std::string Percent(uint64_t part, uint64_t whole) {
  if (whole == 0) return "-";
  return absl::StrFormat(
      "%.2f%%", 100 * static_cast<double>(part) / static_cast<double>(whole));
}

template <typename... Cells>
std::string Row(const Cells &...cells) {
  return absl::StrCat("| ", absl::StrJoin({absl::StrCat(cells)...}, " | "),
                      " |\n");
}

// A table's first two rows.
template <typename... Cells>
std::string Head(const Cells &...cells) {
  std::string head = Row(cells...);
  for (size_t i = 0; i < sizeof...(cells); ++i) absl::StrAppend(&head, "|---");
  return absl::StrCat(head, "|\n");
}

}  // namespace

std::string SizeText(uint64_t size) {
  constexpr uint64_t kKibi = 1024;
  if (size == 0) return "0 B";
  if (size % (kKibi * kKibi * kKibi) == 0) {
    return absl::StrCat(size / (kKibi * kKibi * kKibi), " GiB");
  }
  if (size % (kKibi * kKibi) == 0) {
    return absl::StrCat(size / (kKibi * kKibi), " MiB");
  }
  if (size % kKibi == 0) return absl::StrCat(size / kKibi, " KiB");
  return absl::StrCat(size, " B");
}

Summary::Summary(std::span<const uint64_t> spacings) {
  for (uint64_t spacing : spacings) {
    given_.spacings[spacing];
    nested_.spacings[spacing];
  }
}

void Summary::AddArchive(const Json &archive) {
  last_is_unfinished_ = archive.is_null();
  if (TextIn(archive, "format") == "loose CD image") {
    AddLooseSet(archive);
  } else {
    AddArchiveTo(given_, archive);
  }
}

void Summary::AddBlock(const Json &block) {
  if (block.contains("loose_file")) {
    if (last_is_unfinished_) {
      // Only its files tell that it is no archive.
      --given_.archives;
      --given_.unfinished;
      ++loose_.sets;
      ++loose_.unfinished;
      last_is_unfinished_ = false;
    }
    AddLooseFile(block);
  } else {
    AddBlockTo(given_, block);
  }
}

bool Summary::is_complete() const {
  return given_.unfinished == 0 && given_.failures.empty() &&
         nested_.failures.empty() && given_.cd.failed == 0 &&
         nested_.cd.failed == 0 && loose_.failures.empty() &&
         loose_.unfinished == 0 && loose_.cd.failed == 0;
}

void Summary::AddLooseSet(const Json &set) {
  ++loose_.sets;
  if (Has(set, "reason")) ++loose_.failures[TextIn(set, "reason")].second;
  Json sheets = set.value("sheets", Json());
  if (sheets.is_array() && sheets.empty()) ++loose_.without_sheet;
  for (const Json &sheet : sheets) {
    ++loose_.sheets[TextIn(sheet, "type")];
    if (Has(sheet, "reason")) {
      ++loose_.failures[TextIn(sheet, "reason")].first;
      continue;
    }
    if (NumberIn(sheet, "missing_files") > 0) {
      ++loose_.sheets_with_missing_files;
    }
    if (Has(sheet, "subchannel_file")) ++loose_.sheets_with_subchannel_file;
    if (NumberIn(sheet, "sessions") > 1) ++loose_.of_several_sessions;
    Json tracks = sheet.value("tracks", Json::object());
    for (const auto &[type, count] : tracks.items()) {
      loose_.tracks[type] += NumberIn(tracks, type);
    }
  }
}

void Summary::AddLooseFile(const Json &file) {
  if (Has(file, "reason")) {
    ++loose_.failures[TextIn(file, "reason")].second;
    return;
  }
  uint64_t size = NumberIn(file, "size");
  for (Count *count :
       {&loose_.files,
        &loose_.types[{TextIn(file, "kind"), TextIn(file, "type")}]}) {
    ++count->number;
    count->bytes += size;
  }
  if (file.contains("samples")) ++loose_.with_samples;
  if (auto image = file.find("cd_image"); image != file.end()) {
    AddCdImage(loose_.cd, *image);
  }
  if (Has(file, "may_have_subchannels")) ++loose_.cd.maybe;
  auto subchannel = file.find("subchannel");
  if (subchannel == file.end()) return;
  if (Has(*subchannel, "reason")) {
    ++loose_
          .failures[absl::StrCat("subchannel data: ",
                                 TextIn(*subchannel, "reason"))]
          .second;
    return;
  }
  ++loose_.subchannels.number;
  loose_.subchannels.bytes += size;
  loose_.packed_subchannels += NumberIn(*subchannel, "packed");
}

void Summary::AddArchiveTo(Totals &totals, const Json &archive) {
  ++totals.archives;
  if (archive.is_null()) {
    ++totals.unfinished;
    return;
  }
  if (Has(archive, "reason")) {
    ++totals.failures[TextIn(archive, "reason")].first;
  }
  for (const Json &set : archive.value("volume_sets", Json::array())) {
    AddNested(set);
  }
  if (uint64_t blocks = NumberIn(archive, "unmeasured_blocks"); blocks > 0) {
    totals.failures["too many blocks inside"].second += blocks;
  }
  if (Has(archive, "solid")) ++totals.solid;
  if (Has(archive, "encrypted")) ++totals.encrypted;
  totals.header_bytes += NumberIn(archive, "header_bytes");
  totals.files += NumberIn(archive, "files");
  totals.empty_files += NumberIn(archive, "empty_files");
  totals.directories += NumberIn(archive, "directories");
  totals.with_modification_time += NumberIn(archive, "with_modification_time");
  totals.with_creation_time += NumberIn(archive, "with_creation_time");
  totals.with_attributes += NumberIn(archive, "with_attributes");
  if (NumberIn(archive, "duplicate_names") > 0) ++totals.with_duplicate_names;
  if (NumberIn(archive, "unsafe_names") > 0) ++totals.with_unsafe_names;
  if (TextIn(archive, "format") == "rar") {
    RarTotals &rar = totals.rar;
    constexpr uint64_t kNewest = 5;
    ++rar.archives;
    if (NumberIn(archive, "version") == kNewest) ++rar.version5;
    if (NumberIn(archive, "volumes") > 1) ++rar.in_volumes;
    rar.volumes += NumberIn(archive, "volumes");
    if (Has(archive, "recovery_record")) ++rar.with_recovery_record;
    if (Has(archive, "locked")) ++rar.locked;
  }
  if (TextIn(archive, "format") != "zip") return;
  ZipTotals &zip = totals.zip;
  ++zip.archives;
  if (Has(archive, "zip64")) ++zip.zip64;
  if (NumberIn(archive, "comment_bytes") > 0) ++zip.with_comment;
  ++zip.marks[TextIn(archive, "mark")];
}

void Summary::AddNested(const Json &archive) {
  AddArchiveTo(nested_, archive);
  for (const Json &block : archive.value("block_records", Json::array())) {
    AddBlockTo(nested_, block);
  }
}

void Summary::AddBlockTo(Totals &totals, const Json &block) {
  for (const Json &set : block.value("volume_sets", Json::array())) {
    AddNested(set);
  }
  if (auto streams = block.find("streams"); streams != block.end()) {
    for (const Json &stream : *streams) AddBlockTo(totals, stream);
    if (uint64_t blocks = NumberIn(block, "unmeasured_blocks"); blocks > 0) {
      totals.failures["too many blocks inside"].second += blocks;
    }
    if (Has(block, "reason")) {
      ++totals.failures[TextIn(block, "reason")].second;
    }
    return;
  }
  if (auto zip = block.find("zip"); zip != block.end()) {
    if (zip->contains("local_header_matches") &&
        !Has(*zip, "local_header_matches")) {
      ++totals.zip.other_local_header;
    }
    for (const Json &id : zip->value("extra_fields", Json::array())) {
      if (id.is_number_integer()) {
        ++totals.zip.extra_fields[id.get<uint64_t>()];
      }
    }
  }
  Json failed = block.value("failed_members", Json::object());
  for (const auto &[reason, count] : failed.items()) {
    std::string row =
        absl::StrCat("members: ", reason, " (", TextIn(block, "method"), ")");
    totals.failures[row].second += NumberIn(failed, reason);
  }
  if (Has(block, "reason")) {
    std::string method = TextIn(block, "method");
    std::string reason = TextIn(block, "reason");
    if (!method.empty()) absl::StrAppend(&reason, " (", method, ")");
    ++totals.failures[reason].second;
    // A rar or tar archive is measured up to where it is damaged.
    if (!block.contains("members")) return;
    if (NumberIn(block, "member_count") == 0) {
      AddSettings(totals, block);
      return;
    }
  }
  if (NumberIn(block, "unopened_members") > 0) {
    ++totals.failures["too many archives and CD images inside"].second;
  }
  if (NumberIn(block, "bytes_after_end") > 0) {
    ++totals.failures["bytes after the end of a tar archive"].second;
  }
  uint64_t unpacked = NumberIn(block, "unpacked");
  ++totals.blocks;
  totals.packed += NumberIn(block, "packed");
  totals.unpacked += unpacked;
  totals.checked += NumberIn(block, "checked");
  std::string name = TextIn(block, "method");
  MethodTotals &method = totals.methods[name];
  ++method.blocks;
  method.packed += NumberIn(block, "packed");
  method.unpacked += unpacked;
  method.largest_block = std::max(method.largest_block, unpacked);
  method.largest_memory =
      std::max(method.largest_memory, NumberIn(block, "decoder_memory"));
  method.cpu_seconds += RealIn(block, "decode_cpu_seconds");
  method.wall_seconds += RealIn(block, "decode_wall_seconds");
  method.dictionary_resets += NumberIn(block, "dictionary_resets");
  method.state_resets += NumberIn(block, "state_resets");
  method.longest_run =
      std::max(method.longest_run, NumberIn(block, "longest_run"));
  AddSettings(totals, block);
  if (auto zlib = block.find("zlib"); zlib != block.end()) {
    AddZlib(totals.zlib, *zlib, NumberIn(block, "packed"));
  }
  for (auto &[spacing, by_spacing] : totals.spacings) {
    if (unpacked > spacing) continue;
    ++by_spacing.short_blocks.number;
    by_spacing.short_blocks.bytes += unpacked;
  }
  for (const Json &spacing : block.value("spacings", Json::array())) {
    AddSpacing(totals, name, unpacked, spacing);
  }
  for (const Json &member : block.value("members", Json::array())) {
    AddMember(totals, member);
  }
  for (const Json &count : block.value("more_members", Json::array())) {
    CountMembers(totals, count, NumberIn(count, "size_bits"),
                 {.number = NumberIn(count, "members"),
                  .bytes = NumberIn(count, "bytes")});
  }
}

void Summary::AddSettings(Totals &totals, const Json &block) {
  for (const Json &coder : block.value("coders", Json::array())) {
    std::string setting = TextIn(coder, "method");
    if (coder.contains("dictionary")) {
      absl::StrAppend(&setting, ", dictionary ",
                      SizeText(NumberIn(coder, "dictionary")));
    }
    if (coder.contains("order")) {
      absl::StrAppend(&setting, ", order ", NumberIn(coder, "order"),
                      ", memory ", SizeText(NumberIn(coder, "memory")));
    }
    if (coder.contains("distance")) {
      absl::StrAppend(&setting, ", distance ", NumberIn(coder, "distance"));
    }
    Count &count = totals.settings[setting];
    // Those of a rar archive stand for all members with the setting.
    count.number += coder.contains("members") ? NumberIn(coder, "members") : 1;
    count.bytes += NumberIn(coder, "unpacked");
  }
}

void Summary::AddZlib(ZlibTotals &zlib, const Json &match, uint64_t packed) {
  auto add = [&](Count &count) {
    ++count.number;
    count.bytes += packed;
  };
  add(zlib.streams);
  if (!Has(match, "settings")) return;
  add(zlib.matched);
  if (!Has(match, "complete")) ++zlib.in_part;
  for (const Json &setting : match["settings"]) {
    add(zlib.settings[absl::StrCat("level ", NumberIn(setting, "level"),
                                   ", memLevel ",
                                   NumberIn(setting, "memory"))]);
  }
}

void Summary::AddSpacing(Totals &totals, const std::string &method,
                         uint64_t unpacked, const Json &spacing) {
  IndexTotals &index =
      totals.spacings[NumberIn(spacing, "spacing")].by_method[method];
  ++index.blocks;
  index.unpacked += unpacked;
  index.checkpoints += NumberIn(spacing, "checkpoints");
  index.full_windows += NumberIn(spacing, "full_window_bytes");
  index.ranges += NumberIn(spacing, "ranges");
  index.index += NumberIn(spacing, "index_bytes");
  index.largest =
      std::max(index.largest, NumberIn(spacing, "largest_checkpoint_bytes"));
  index.zstd_checkpoints += NumberIn(spacing, "zstd_checkpoints");
  index.zstd_from += NumberIn(spacing, "zstd_from_bytes");
  index.zstd += NumberIn(spacing, "zstd_bytes");
  index.movable += NumberIn(spacing, "movable_checkpoints");
  index.moved_index += NumberIn(spacing, "moved_index_bytes");
  index.typical_seconds += RealIn(spacing, "typical_segment_cpu_seconds");
  index.worst_seconds = std::max(index.worst_seconds,
                                 RealIn(spacing, "worst_segment_cpu_seconds"));
}

void Summary::CountMembers(Totals &totals, const Json &type, uint64_t size_bits,
                           Count members) {
  size_t bucket =
      std::min<size_t>((size_bits + 1) / 2, totals.member_sizes.size() - 1);
  for (Count *count :
       {&std::span(totals.member_sizes)[bucket],
        &totals.types[{TextIn(type, "kind"), TextIn(type, "type")}]}) {
    count->number += members.number;
    count->bytes += members.bytes;
  }
}

void Summary::AddCdImage(CdTotals &cd, const Json &image) {
  if (Has(image, "reason")) {
    ++cd.failed;
    return;
  }
  ++cd.images;
  uint64_t audio = NumberIn(image, "audio_sectors");
  uint64_t sectors = NumberIn(image, "sectors");
  if (sectors > 0 && audio == sectors) ++cd.audio_images;
  if (NumberIn(image, "stride") > kCdSectorBytes) ++cd.with_subchannels;
  if (NumberIn(image, "trailing_bytes") > 0) ++cd.with_trailing_bytes;
  cd.sectors["audio"].first += audio;
  cd.silent += NumberIn(image, "silent_sectors");
  cd.big_endian += NumberIn(image, "big_endian_sectors");
  cd.flac_bytes += NumberIn(image, "flac_bytes");
  auto add = [&](std::string_view kind, uint64_t all, uint64_t exact) {
    std::pair<uint64_t, uint64_t> &count = cd.sectors[kind];
    count.first += all;
    count.second += exact;
  };
  uint64_t mode0 = NumberIn(image, "mode0_sectors");
  add("mode 0", mode0, mode0 - NumberIn(image, "mode0_not_zero"));
  for (auto [field, kind] :
       {std::pair("mode1", "mode 1"), std::pair("form1", "mode 2 form 1")}) {
    Json coded = image.value(field, Json::object());
    add(kind, NumberIn(coded, "sectors"), NumberIn(coded, "exact"));
  }
  // An EDC of zero is as good as a right one: it is one bit to remember.
  add("mode 2 form 2", NumberIn(image, "form2_sectors"),
      NumberIn(image, "form2_exact") + NumberIn(image, "form2_zero_edc"));
  add("mode 2 without a form", NumberIn(image, "formless_sectors"), 0);
  add("unknown mode", NumberIn(image, "unknown_mode_sectors"), 0);
  cd.in_place += NumberIn(image, "addresses_in_place");
  cd.address_jumps += NumberIn(image, "address_jumps");
}

void Summary::AddMember(Totals &totals, const Json &member) {
  uint64_t size = NumberIn(member, "size");
  CountMembers(totals, member, static_cast<uint64_t>(std::bit_width(size)),
               {.number = 1, .bytes = size});
  if (auto image = member.find("cd_image"); image != member.end()) {
    AddCdImage(totals.cd, *image);
  }
  if (Has(member, "may_have_subchannels")) ++totals.cd.maybe;
  auto archive = member.find("archive");
  if (archive == member.end()) return;
  AddNested(*archive);
}

std::string Summary::Markdown() const {
  std::string out;
  if (given_.archives > 0 || loose_.sets == 0) {
    out = absl::StrCat("# Survey of archives\n\n", MarkdownOf(given_));
  }
  if (nested_.archives > 0) {
    absl::StrAppend(&out,
                    "\n# Archives inside them, however deep\n\n"
                    "The tables above count each as one member.\n\n",
                    MarkdownOf(nested_));
  }
  if (loose_.sets > 0) {
    absl::StrAppend(&out, out.empty() ? "" : "\n", LooseMarkdown());
  }
  return out;
}

std::string Summary::LooseMarkdown() const {
  std::string out = absl::StrFormat(
      "# Loose CD images\n\n"
      "%d sets of files, %d files, %s MiB. They are not in the tables above.\n",
      loose_.sets, loose_.files.number, Mebibytes(loose_.files.bytes));
  if (loose_.unfinished > 0) {
    absl::StrAppendFormat(&out,
                          "\n%d of the sets are not finished; their finished "
                          "files are counted.\n",
                          loose_.unfinished);
  }
  if (!loose_.failures.empty()) {
    absl::StrAppend(&out, "\n## Not understood or not read\n\n",
                    Head("reason", "sheets", "sets or files"));
    for (const auto &[reason, count] : loose_.failures) {
      absl::StrAppend(&out, Row(reason, count.first, count.second));
    }
  }
  absl::StrAppend(&out, "\n## Sheets\n\n", Head("what", "number"));
  for (const auto &[type, count] : loose_.sheets) {
    absl::StrAppend(&out, Row(absl::StrCat(".", type), count));
  }
  absl::StrAppend(
      &out, Row("sets without one", loose_.without_sheet),
      Row("that name a file that was not given",
          loose_.sheets_with_missing_files),
      Row("of several sessions", loose_.of_several_sessions),
      Row("with a subchannel file", loose_.sheets_with_subchannel_file), "\n",
      Head("tracks, and bytes of a sector", "number"));
  for (const auto &[type, count] : loose_.tracks) {
    absl::StrAppend(&out, Row(type, count));
  }
  absl::StrAppend(&out, "\n## Files by type\n\n",
                  Head("kind", "type", "files", "MiB"));
  for (const auto &[type, count] : loose_.types) {
    absl::StrAppend(&out, Row(type.first, type.second, count.number,
                              Mebibytes(count.bytes)));
  }
  absl::StrAppend(
      &out, "\n", Head("what", "number"),
      Row("audio files with the samples of a CD", loose_.with_samples),
      Row("subchannel files", loose_.subchannels.number),
      Row("subchannel MiB", Mebibytes(loose_.subchannels.bytes)),
      Row("subchannel data as refold stores it, of before",
          Percent(loose_.packed_subchannels, loose_.subchannels.bytes)),
      CdMarkdown(loose_.cd));
  return out;
}

std::string Summary::MarkdownOf(const Totals &totals) {
  std::string out = absl::StrFormat(
      "%d archives, %d blocks measured, %s MiB packed, %s MiB unpacked, of\n"
      "which %s had a CRC-32 in the archive and matched it.\n",
      totals.archives, totals.blocks, Mebibytes(totals.packed),
      Mebibytes(totals.unpacked), Percent(totals.checked, totals.unpacked));
  if (totals.unfinished > 0) {
    absl::StrAppendFormat(&out,
                          "\n%d of the archives are not finished; their "
                          "finished blocks are counted.\n",
                          totals.unfinished);
  }
  if (!totals.failures.empty()) {
    absl::StrAppend(&out, "\n## Not measured\n\n",
                    Head("reason", "archives", "blocks or members"));
    for (const auto &[reason, count] : totals.failures) {
      absl::StrAppend(&out, Row(reason, count.first, count.second));
    }
  }

  absl::StrAppend(
      &out, "\n## Archives\n\n", Head("what", "number"),
      Row("solid archives", totals.solid),
      Row("archives with an encrypted block", totals.encrypted),
      Row("archives with a name twice", totals.with_duplicate_names),
      Row("archives with an unsafe name", totals.with_unsafe_names),
      Row("files and directories", totals.files),
      Row("directories", totals.directories),
      Row("empty files", totals.empty_files),
      Row("with a modification time", totals.with_modification_time),
      Row("with a creation time", totals.with_creation_time),
      Row("with attributes", totals.with_attributes),
      Row("bytes of headers", totals.header_bytes));

  absl::StrAppend(
      &out,
      "\n## Decoding whole blocks\n\n"
      "Speed is unpacked MiB for each second of processor time.\n\n",
      Head("method", "blocks", "packed MiB", "unpacked MiB",
           "largest block MiB", "most decoder memory MiB", "CPU s", "wall s",
           "MiB/s"));
  for (const auto &[name, method] : totals.methods) {
    double speed =
        static_cast<double>(method.unpacked) / kMebibyte / method.cpu_seconds;
    absl::StrAppend(
        &out,
        Row(name, method.blocks, Mebibytes(method.packed),
            Mebibytes(method.unpacked), Mebibytes(method.largest_block),
            Mebibytes(method.largest_memory),
            absl::StrFormat("%.1f", method.cpu_seconds),
            absl::StrFormat("%.1f", method.wall_seconds),
            method.cpu_seconds > 0 ? absl::StrFormat("%.0f", speed) : "-"));
  }

  absl::StrAppend(&out, "\n## Settings of the coders\n\n",
                  Head("setting", "coders or members", "unpacked MiB"));
  for (const auto &[setting, count] : totals.settings) {
    absl::StrAppend(&out, Row(setting, count.number, Mebibytes(count.bytes)));
  }

  absl::StrAppend(&out,
                  "\n## Blocks that need no index\n\n"
                  "Blocks no longer than the spacing, of every method.\n\n",
                  Head("checkpoint every", "blocks", "of blocks", "of bytes"));
  for (const auto &[spacing, by_spacing] : totals.spacings) {
    const Count &count = by_spacing.short_blocks;
    absl::StrAppend(&out, Row(SizeText(spacing), count.number,
                              Percent(count.number, totals.blocks),
                              Percent(count.bytes, totals.unpacked)));
  }

  absl::StrAppend(
      &out,
      "\n## Index size\n\n"
      "Of the LZMA, LZMA2 and Deflate streams in blocks longer than the "
      "spacing. The\n"
      "index is the needed bytes, the table of their ranges and the decoder\n"
      "states. zstd, at its default level, takes the needed bytes and the\n"
      "table of each checkpoint, where they fit in the memory that is kept\n"
      "for it. A checkpoint is moved to a dictionary reset at it or less than\n"
      "half a spacing before it.\n\n",
      Head("checkpoint every", "method", "blocks", "checkpoints",
           "full windows MiB", "ranges", "index MiB", "index of unpacked",
           "largest checkpoint MiB", "with zstd, of before",
           "checkpoints with zstd", "moved", "index if moved, of unpacked"));
  for (const auto &[spacing, by_spacing] : totals.spacings) {
    for (const auto &[name, index] : by_spacing.by_method) {
      absl::StrAppend(
          &out,
          Row(SizeText(spacing), name, index.blocks, index.checkpoints,
              Mebibytes(index.full_windows), index.ranges,
              Mebibytes(index.index), Percent(index.index, index.unpacked),
              Mebibytes(index.largest), Percent(index.zstd, index.zstd_from),
              index.zstd_checkpoints, index.movable,
              Percent(index.moved_index, index.unpacked)));
    }
  }

  absl::StrAppend(
      &out,
      "\n## Decoding from one checkpoint to the next\n\n"
      "Processor seconds for one spacing of a block's output: the mean of the\n"
      "blocks' medians, and the most of any block.\n\n",
      Head("checkpoint every", "method", "typical s", "worst s"));
  for (const auto &[spacing, by_spacing] : totals.spacings) {
    for (const auto &[name, index] : by_spacing.by_method) {
      absl::StrAppend(
          &out,
          Row(SizeText(spacing), name,
              absl::StrFormat("%.3f", index.typical_seconds /
                                          static_cast<double>(index.blocks)),
              absl::StrFormat("%.3f", index.worst_seconds)));
    }
  }

  absl::StrAppend(
      &out,
      "\n## LZMA2 resets\n\n"
      "Counted in the measured blocks, without the reset that begins each\n"
      "stream. A checkpoint at a dictionary reset stores nothing; one at a\n"
      "state reset stores no decoder state. The longest run is the most\n"
      "output with no dictionary reset in it.\n\n",
      Head("method", "dictionary resets", "state resets", "longest run MiB"));
  for (const auto &[name, method] : totals.methods) {
    if (method.longest_run == 0) continue;
    absl::StrAppend(&out,
                    Row(name, method.dictionary_resets, method.state_resets,
                        Mebibytes(method.longest_run)));
  }

  absl::StrAppend(&out, "\n## Members by size\n\n",
                  Head("smaller than", "members", "MiB"));
  uint64_t limit = 1;
  for (const Count &count : totals.member_sizes) {
    if (count.number > 0) {
      absl::StrAppend(&out, Row(limit == 0 ? "16 EiB" : SizeText(limit),
                                count.number, Mebibytes(count.bytes)));
    }
    limit *= 4;
  }

  absl::StrAppend(&out, "\n## Members by type\n\n",
                  Head("kind", "type", "members", "MiB"));
  for (const auto &[type, count] : totals.types) {
    absl::StrAppend(&out, Row(type.first, type.second, count.number,
                              Mebibytes(count.bytes)));
  }
  absl::StrAppend(&out, CdMarkdown(totals.cd), ZipMarkdown(totals.zip),
                  RarMarkdown(totals.rar), ZlibMarkdown(totals.zlib));
  return out;
}

std::string Summary::ZipMarkdown(const ZipTotals &zip) {
  if (zip.archives == 0) return "";
  std::string out = absl::StrCat(
      "\n## Zip archives\n\n"
      "Each of their members is a block above, if it is not empty.\n\n",
      Head("what", "number"), Row("archives", zip.archives),
      Row("with zip64 records", zip.zip64),
      Row("with a comment", zip.with_comment),
      Row("members whose two headers differ", zip.other_local_header));
  absl::StrAppend(&out, "\n", Head("made as", "archives"));
  for (const auto &[mark, count] : zip.marks) {
    absl::StrAppend(&out, Row(mark, count));
  }
  absl::StrAppend(&out, "\n", Head("extra field", "members"));
  for (const auto &[id, count] : zip.extra_fields) {
    absl::StrAppend(&out, Row(absl::StrFormat("0x%04x", id), count));
  }
  return out;
}

std::string Summary::RarMarkdown(const RarTotals &rar) {
  if (rar.archives == 0) return "";
  return absl::StrCat(
      "\n## Rar archives\n\n"
      "Each is one block above, and so is each tar archive.\n\n",
      Head("what", "number"), Row("archives", rar.archives),
      Row("of RAR 5 or later", rar.version5),
      Row("in several volumes", rar.in_volumes),
      Row("volumes of all archives", rar.volumes),
      Row("with a recovery record", rar.with_recovery_record),
      Row("locked", rar.locked));
}

std::string Summary::ZlibMarkdown(const ZlibTotals &zlib) {
  if (zlib.streams.number == 0) return "";
  std::string out = absl::StrCat(
      "\n## Deflate streams that zlib makes again\n\n"
      "Bit for bit, from what they unpack to. Only the first 64 MiB of that\n"
      "are compared. A stream may come out the same from several settings.\n\n",
      Head("settings", "streams", "of streams", "packed MiB",
           "of packed bytes"));
  auto add = [&](std::string_view name, const Count &count) {
    absl::StrAppend(
        &out,
        Row(name, count.number, Percent(count.number, zlib.streams.number),
            Mebibytes(count.bytes), Percent(count.bytes, zlib.streams.bytes)));
  };
  add("all streams", zlib.streams);
  add("any", zlib.matched);
  for (const auto &[settings, count] : zlib.settings) add(settings, count);
  if (zlib.in_part > 0) {
    absl::StrAppend(&out, "\n", zlib.in_part,
                    " of the streams are longer than what was compared.\n");
  }
  return out;
}

std::string Summary::CdMarkdown(const CdTotals &cd) {
  if (cd.images + cd.failed + cd.maybe == 0) return "";
  std::string out = absl::StrCat(
      "\n## CD images\n\n", Head("what", "number"),
      Row("raw images", cd.images), Row("of audio alone", cd.audio_images),
      Row("with subchannel data", cd.with_subchannels),
      Row("with bytes after the last sector", cd.with_trailing_bytes),
      Row("not scanned for a failure", cd.failed),
      Row("maybe with subchannel data, not scanned", cd.maybe),
      Row("sectors with the address of their place", cd.in_place),
      Row("jumps of the address", cd.address_jumps),
      Row("silent audio sectors", cd.silent),
      Row("audio sectors that look big-endian", cd.big_endian));
  auto audio = cd.sectors.find("audio");
  uint64_t audio_bytes =
      audio == cd.sectors.end() ? 0 : audio->second.first * kCdSectorBytes;
  absl::StrAppend(
      &out, Row("audio MiB", Mebibytes(audio_bytes)),
      Row("audio as FLAC, of before", Percent(cd.flac_bytes, audio_bytes)),
      "\nFor data sectors, whether what surrounds their user data can be made\n"
      "again from it.\n\n",
      Head("sectors", "number", "can be", "share"));
  for (const auto &[kind, count] : cd.sectors) {
    if (kind == "audio" || count.first == 0) continue;
    absl::StrAppend(&out, Row(kind, count.first, count.second,
                              Percent(count.second, count.first)));
  }
  return out;
}

}  // namespace refold
