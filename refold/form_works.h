// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a part of each function takes to make, for refold/read_time.h.
#ifndef REFOLD_FORM_WORKS_H_
#define REFOLD_FORM_WORKS_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace refold {

// What the work of a function follows from. A step is what
// refold/testonly/work_meter.h counts. read_time_test holds these numbers to
// what is counted.
struct FormWork {
  // How a read finds what it needs.
  enum class Reads : uint8_t {
    // Bytes of the inputs are passed on, which takes some tenths of a second at
    // most, and is not counted.
    kThrough,
    // By chunks of refold/chunk_table.h: the last input is the record, and the
    // first, if there are two, the contents.
    kChunks,
    // By the parts that it tells of (Bytes::PartsFrom), from inputs that are
    // stored as they are.
    kParts,
    // The same, but the inputs may be made themselves. To make a part only
    // moves bytes, or packs zeros in no time, so it is tried what that reads.
    kTriedParts,
    // Perhaps all of the inputs.
    kAll,
  };

  // The function's, and its version.
  std::string_view function;
  Reads reads = Reads::kChunks;
  // Which input, from 0 on, says where the bytes of the others go, if one does.
  // It is for kThrough and kTriedParts.
  int map = -1;
  // How much before its contents a chunk may need, as they were packed with it.
  uint64_t window = 0;
  // Whether the record of each chunk begins with how much it needs, as a short
  // number.
  bool has_window_in_record = false;
  // For each byte of a part or chunk that comes out.
  double steps_per_packed = 0;
  // For each byte of its contents, without the window, and of its record.
  double steps_per_contents = 0;
  double steps_per_record = 0;
  // Where in the record of a chunk a number says how much is searched for
  // matches (DeflateRun), if one does, and for each of those.
  std::optional<uint64_t> searched_at = {};
  double steps_per_searched = 0;
  // For each block of a JPEG that comes out, and for each number of these up to
  // the last that is not 0 (JpegRows).
  double steps_per_block = 0;
  double steps_per_number = 0;
  // For each block that a scan of several has, and for each number of these
  // that it may have (JpegScansWork).
  double steps_per_scan_block = 0;
  double steps_per_scan_number = 0;
  // Instead of that for its contents if the record is less than a hundredth of
  // what comes out: so are those of PPMd, which takes longer. 0 if it is the
  // same.
  double steps_per_contents_alone = 0;
  double steps_more = 0;
  // Of one core of the reference machine for a step, while the others are idle
  // or do the same.
  double nanoseconds = 0;
  // Whether it is for sound or films.
  bool plays = false;
};
// Of all functions but those of the deep archive.
std::span<const FormWork> FormWorks();

}  // namespace refold

#endif  // REFOLD_FORM_WORKS_H_
