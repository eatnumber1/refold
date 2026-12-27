// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Adds up the records of a survey into the tables of milestone 1. It names no
// file, so that it can be shown to others.
#ifndef REFOLD_SUMMARY_H_
#define REFOLD_SUMMARY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "refold/survey.h"

namespace refold {

class Summary {
 public:
  explicit Summary(std::span<const uint64_t> spacings);

  // An archive that was given, not one inside another; null for one that is
  // not finished.
  void AddArchive(const Json &archive);
  // A block of such an archive, a group of the members of a zip archive, or a
  // file of a loose CD image.
  void AddBlock(const Json &block);

  // Whether anything was not measured, or not finished.
  bool is_complete() const;
  // In Markdown.
  std::string Markdown() const;

 private:
  struct Count {
    uint64_t number = 0;
    uint64_t bytes = 0;
  };
  struct MethodTotals {
    uint64_t blocks = 0;
    uint64_t packed = 0;
    uint64_t unpacked = 0;
    uint64_t largest_block = 0;
    uint64_t largest_memory = 0;
    double cpu_seconds = 0;
    double wall_seconds = 0;
    uint64_t dictionary_resets = 0;
    uint64_t state_resets = 0;
    uint64_t longest_run = 0;
  };
  struct IndexTotals {
    uint64_t blocks = 0;
    uint64_t unpacked = 0;
    uint64_t checkpoints = 0;
    uint64_t full_windows = 0;
    uint64_t ranges = 0;
    uint64_t index = 0;
    uint64_t largest = 0;
    uint64_t zstd_checkpoints = 0;
    uint64_t zstd_from = 0;
    uint64_t zstd = 0;
    uint64_t movable = 0;
    uint64_t moved_index = 0;
    // The sum of the blocks' medians, and the most of any segment.
    double typical_seconds = 0;
    double worst_seconds = 0;
  };
  struct SpacingTotals {
    // Every block no longer than the spacing, whatever its method.
    Count short_blocks;
    absl::btree_map<std::string, IndexTotals> by_method;
  };
  struct CdTotals {
    uint64_t images = 0;
    uint64_t audio_images = 0;
    uint64_t with_subchannels = 0;
    uint64_t with_trailing_bytes = 0;
    uint64_t failed = 0;
    // Named and sized like an image with subchannel data, but not scanned.
    uint64_t maybe = 0;
    uint64_t silent = 0;
    uint64_t big_endian = 0;
    uint64_t flac_bytes = 0;
    uint64_t in_place = 0;
    uint64_t address_jumps = 0;
    // By kind: all, and those that can be rebuilt.
    absl::btree_map<std::string_view, std::pair<uint64_t, uint64_t>> sectors;
  };
  struct ZipTotals {
    uint64_t archives = 0;
    uint64_t zip64 = 0;
    uint64_t with_comment = 0;
    absl::btree_map<std::string, uint64_t> marks;
    // Members whose two headers do not say the same.
    uint64_t other_local_header = 0;
    // Archives' members with each kind of extra field.
    absl::btree_map<uint64_t, uint64_t> extra_fields;
  };
  struct RarTotals {
    uint64_t archives = 0;
    uint64_t version5 = 0;
    uint64_t in_volumes = 0;
    uint64_t volumes = 0;
    uint64_t with_recovery_record = 0;
    uint64_t locked = 0;
  };
  // Deflate streams that zlib made again, or could not.
  struct ZlibTotals {
    Count streams;
    Count matched;
    // Of those matched: not compared to their ends.
    uint64_t in_part = 0;
    // By the settings: those that each of them matched.
    absl::btree_map<std::string, Count> settings;
  };
  // Files of CD images that are in no archive.
  struct LooseTotals {
    uint64_t sets = 0;
    uint64_t unfinished = 0;
    uint64_t without_sheet = 0;
    // By a sheet's extension.
    absl::btree_map<std::string, uint64_t> sheets;
    uint64_t sheets_with_missing_files = 0;
    uint64_t sheets_with_subchannel_file = 0;
    uint64_t of_several_sessions = 0;
    // By type and the bytes of a sector.
    absl::btree_map<std::string, uint64_t> tracks;
    // By reason: sheets, and files.
    absl::btree_map<std::string, std::pair<uint64_t, uint64_t>> failures;
    absl::btree_map<std::pair<std::string, std::string>, Count> types;
    Count files;
    Count subchannels;
    uint64_t packed_subchannels = 0;
    // Audio files with the samples of a CD.
    uint64_t with_samples = 0;
    CdTotals cd;
  };
  // The archives that were given, or those inside others.
  struct Totals {
    uint64_t archives = 0;
    uint64_t unfinished = 0;
    uint64_t solid = 0;
    uint64_t encrypted = 0;
    uint64_t header_bytes = 0;
    uint64_t files = 0;
    uint64_t empty_files = 0;
    uint64_t directories = 0;
    uint64_t with_modification_time = 0;
    uint64_t with_creation_time = 0;
    uint64_t with_attributes = 0;
    uint64_t with_duplicate_names = 0;
    uint64_t with_unsafe_names = 0;
    uint64_t blocks = 0;
    uint64_t packed = 0;
    uint64_t unpacked = 0;
    uint64_t checked = 0;
    // By reason: archives, and blocks.
    absl::btree_map<std::string, std::pair<uint64_t, uint64_t>> failures;
    absl::btree_map<std::string, MethodTotals> methods;
    // By a coder's settings: its blocks, and their unpacked bytes.
    absl::btree_map<std::string, Count> settings;
    absl::btree_map<uint64_t, SpacingTotals> spacings;
    // Members of less than 4^i bytes, but not less than 4^(i-1).
    std::array<Count, 33> member_sizes;
    // By kind and type.
    absl::btree_map<std::pair<std::string, std::string>, Count> types;
    CdTotals cd;
    ZipTotals zip;
    RarTotals rar;
    ZlibTotals zlib;
  };

  void AddArchiveTo(Totals &totals, const Json &archive);
  void AddNested(const Json &archive);
  void AddLooseSet(const Json &set);
  void AddLooseFile(const Json &file);
  void AddBlockTo(Totals &totals, const Json &block);
  static void AddSettings(Totals &totals, const Json &block);
  static void AddSpacing(Totals &totals, const std::string &method,
                         uint64_t unpacked, const Json &spacing);
  void AddMember(Totals &totals, const Json &member);
  static void CountMembers(Totals &totals, const Json &type, uint64_t size_bits,
                           Count members);
  static void AddCdImage(CdTotals &cd, const Json &image);
  static void AddZlib(ZlibTotals &zlib, const Json &match, uint64_t packed);
  static std::string ZipMarkdown(const ZipTotals &zip);
  static std::string RarMarkdown(const RarTotals &rar);
  static std::string ZlibMarkdown(const ZlibTotals &zlib);
  static std::string CdMarkdown(const CdTotals &cd);
  std::string LooseMarkdown() const;
  static std::string MarkdownOf(const Totals &totals);

  Totals given_;
  Totals nested_;
  LooseTotals loose_;
  // Whether the last archive was one that is not finished.
  bool last_is_unfinished_ = false;
};

// A size as ParseSize reads it but for the space, in the largest unit that
// divides it.
std::string SizeText(uint64_t size);

}  // namespace refold

#endif  // REFOLD_SUMMARY_H_
