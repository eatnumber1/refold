// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the writers of the two records about JPEG pictures have in common
// (refold/jpeg_writer.h, refold/jpeg_scans_writer.h): how pictures are found in
// a file of any kind, and how what is no picture goes to the rest.
#ifndef REFOLD_JPEG_REST_H_
#define REFOLD_JPEG_REST_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/stream_parts.h"

namespace refold {

// About what the table has for a chunk, and the other chunk that it cuts in
// two. A chunk that saves no more is stored as it is.
inline constexpr size_t kJpegChunkCost = 32;
// The most that a chunk of other bytes has.
inline constexpr size_t kMostJpegOther = size_t{1} << 20;

// The next headers of a picture from `looked` on that `is_known` takes. Moves
// `looked` behind them, or to the end of the file. What is before the first
// segment that a scan takes is no part of them, so that a small picture in
// there, as cameras write one, is found too.
absl::StatusOr<std::optional<std::vector<uint8_t>>> FindJpegHeaders(
    const Bytes &file, uint64_t &looked,
    absl::FunctionRef<bool(std::span<const uint8_t>)> is_known);

// Writes the rest, and the table of the chunks that make a file from it.
class JpegRestWriter {
 public:
  // The files are empty. All of them have to outlive this.
  JpegRestWriter(const Bytes &file, const bedrock::FileDescriptor &rest,
                 const bedrock::FileDescriptor &record)
      : file_(file), rest_(rest), table_(record) {}

  // What comes next in the file, up to `end` of it, is in the rest.
  absl::Status OthersUpTo(uint64_t end);
  // So are these bytes, which come next in the file.
  absl::Status Others(std::span<const uint8_t> bytes);
  // Those that come next are made by a chunk.
  absl::Status Add(uint64_t contents_offset, uint64_t contents_size,
                   std::span<const uint8_t> packed, std::string_view record);
  // Appends to the rest what is not in the file.
  absl::Status AddToRest(std::span<const uint8_t> bytes);
  // How many bytes the rest has.
  uint64_t rest_size() const { return rest_.written() + others_.size(); }

  // After the last byte of the file.
  absl::Status Finish();

 private:
  absl::Status EndOthers();

  const Bytes &file_;
  PartWriter rest_;
  ChunkTableWriter table_;
  // Up to where the file is in the rest or the record.
  uint64_t given_ = 0;
  // What is not yet in the rest.
  std::vector<uint8_t> others_;
};

}  // namespace refold

#endif  // REFOLD_JPEG_REST_H_
