// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoints.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/file_bytes.h"
#include "refold/sdk.h"
#include "refold/spool.h"

namespace refold {
namespace {

// The table has two numbers for each checkpoint, its place in the stream and
// where its part ends in the file, and at last how many there are.
constexpr uint64_t kNumberBytes = sizeof(NumberBytes);
constexpr uint64_t kRowBytes = 2 * kNumberBytes;

absl::Status Damaged() {
  return absl::DataLossError("Damaged checkpoints of a stream");
}

// A part of what WriteCheckpoints writes: its CRC-32, as the decoders trust
// some of it, then the state, and then the needed bytes.
std::string EncodePart(std::string_view state, std::string_view needed) {
  std::string body;
  AppendText(body, state);
  body += needed;
  Crc32 crc32;
  crc32.Update(bedrock::BlobOf(body));
  std::string part;
  AppendNumber(part, crc32.value());
  part += body;
  return part;
}

absl::Status RestoreFrom(ByteSource &source, std::string_view part) {
  Decoder decoder = {.left = part};
  uint64_t expected = decoder.Number();
  Crc32 crc32;
  crc32.Update(bedrock::BlobOf(decoder.left));
  if (crc32.value() != expected) return Damaged();
  Decoder state = {.left = decoder.Text()};
  if (!decoder.ok) return Damaged();
  RETURN_IF_ERROR(source.Restore(state, decoder));
  if (!state.ok || !state.left.empty() || !decoder.ok ||
      !decoder.left.empty()) {
    return Damaged();
  }
  return absl::OkStatus();
}

// Between two checkpoints, or an end of the stream.
struct Stretch {
  uint64_t begin = 0;
  uint64_t end = 0;
  // The part of the checkpoint at `begin`. Empty at the front of the stream.
  uint64_t part_begin = 0;
  uint64_t part_end = 0;
};

// What all stretches of a stream share.
struct Stream {
  StreamOpener open;
  const Bytes &checkpoints;
  uint64_t size;
  // How many checkpoints there are, and where their table is.
  uint64_t count;
  uint64_t table;

  struct Row {
    uint64_t place = 0;
    uint64_t part_end = 0;
  };
  absl::StatusOr<Row> ReadRow(uint64_t index) const {
    std::array<uint8_t, kRowBytes> bytes;
    RETURN_IF_ERROR(checkpoints.ReadAt(table + index * kRowBytes, bytes));
    std::string text(bytes.begin(), bytes.end());
    Decoder decoder = {.left = text};
    return Row{.place = decoder.Number(), .part_end = decoder.Number()};
  }

  // The one that has `offset`.
  absl::StatusOr<Stretch> Find(uint64_t offset) const {
    // The checkpoints before `low` are not after it, and those from `high` on
    // are.
    uint64_t low = 0;
    uint64_t high = count;
    Row last;
    Row next = {.place = size};
    while (low < high) {
      uint64_t middle = low + (high - low) / 2;
      ASSIGN_OR_RETURN(Row row, ReadRow(middle));
      if (row.place <= offset) {
        low = middle + 1;
        last = row;
      } else {
        high = middle;
        next = row;
      }
    }
    Stretch found = {
        .begin = last.place, .end = next.place, .part_end = last.part_end};
    if (low > 1) {
      ASSIGN_OR_RETURN(Row before, ReadRow(low - 2));
      found.part_begin = before.part_end;
    }
    if (found.end > size || found.part_begin > found.part_end ||
        found.part_end > table) {
      return Damaged();
    }
    return found;
  }

  absl::StatusOr<std::unique_ptr<ByteSource>> Open(
      const Stretch &stretch) const {
    ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source, open());
    if (stretch.begin != 0) {
      absl::FixedArray<uint8_t> part(
          static_cast<size_t>(stretch.part_end - stretch.part_begin));
      RETURN_IF_ERROR(
          checkpoints.ReadAt(stretch.part_begin, std::span<uint8_t>(part)));
      RETURN_IF_ERROR(
          RestoreFrom(*source, std::string(part.begin(), part.end())));
    }
    return source;
  }
};

class CheckpointedBytes : public Bytes {
 public:
  CheckpointedBytes(std::string directory, Stream stream)
      : directory_(std::move(directory)), stream_(std::move(stream)) {}

  uint64_t size() const override { return stream_.size; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    while (!out.empty()) {
      ASSIGN_OR_RETURN(Kept * stretch, Take(offset));
      size_t count = static_cast<size_t>(
          std::min<uint64_t>(out.size(), stretch->end - offset));
      absl::Status status =
          stretch->bytes->ReadAt(offset - stretch->begin, out.first(count));
      GiveBack(*stretch);
      RETURN_IF_ERROR(status);
      offset += count;
      out = out.subspan(count);
    }
    return absl::OkStatus();
  }

 private:
  // Each takes a file number, what it unpacks to on the disk, and until all of
  // it was read the memory of a decoder. There are more only while more are
  // read.
  static constexpr size_t kMostKept = 4;

  struct Kept {
    uint64_t begin;
    uint64_t end;
    std::unique_ptr<const Bytes> bytes;
    // How many reads there are of it. It stays until they end.
    size_t readers;
  };

  absl::StatusOr<Kept *> Take(uint64_t offset) const {
    absl::MutexLock lock(mutex_);
    auto found = absl::c_find_if(kept_, [&](const Kept &kept) {
      return kept.begin <= offset && offset < kept.end;
    });
    if (found == kept_.end()) {
      ASSIGN_OR_RETURN(Stretch stretch, stream_.Find(offset));
      ASSIGN_OR_RETURN(
          std::unique_ptr<const Bytes> bytes,
          Spool(directory_, stretch.end - stretch.begin,
                [this, stretch] { return stream_.Open(stretch); }));
      LeaveAtMost(kMostKept - 1);
      found = kept_.insert(kept_.end(), {.begin = stretch.begin,
                                         .end = stretch.end,
                                         .bytes = std::move(bytes),
                                         .readers = 0});
    }
    kept_.splice(kept_.begin(), kept_, found);
    ++found->readers;
    return &*found;
  }

  void GiveBack(Kept &stretch) const {
    absl::MutexLock lock(mutex_);
    --stretch.readers;
    LeaveAtMost(kMostKept);
  }

  // Beside those that are being read.
  void LeaveAtMost(size_t most) const ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    for (auto kept = kept_.end();
         kept_.size() > most && kept != kept_.begin();) {
      --kept;
      if (kept->readers == 0) kept = kept_.erase(kept);
    }
  }

  const std::string directory_;
  const Stream stream_;
  mutable absl::Mutex mutex_;
  // The one that was read last is the first.
  mutable std::list<Kept> kept_ ABSL_GUARDED_BY(mutex_);
};

// Whether a checkpoint is due where `source` is, `seconds` after the last.
bool IsDue(const ByteSource &source, double seconds, double limit) {
  // How much longer than wanted a stretch may take until the decoder forgets.
  // 7-Zip's strongest PPMd takes 3 times the default for what does not shrink.
  constexpr double kMostPatience = 4;
  switch (source.forgets()) {
    case ByteSource::Forgets::kNever:
      return seconds >= limit;
    case ByteSource::Forgets::kLater:
      return seconds >= limit * kMostPatience;
    case ByteSource::Forgets::kJustNow:
      // It may not do so again in time.
      return seconds >= limit / 2;
  }
}

}  // namespace

absl::StatusOr<std::vector<uint64_t>> WriteCheckpoints(
    ByteSource &source, uint64_t size, const CheckpointSpacing &spacing,
    SecondsTo seconds, const bedrock::FileDescriptor &out) {
  std::vector<uint64_t> parts;
  std::string table;
  uint64_t written = 0;
  std::string state;
  // Where the last checkpoint is.
  uint64_t begin = 0;
  double begin_seconds = seconds(0);
  // Its part is known when the next one is reached.
  auto finish_part = [&]() -> absl::Status {
    if (begin == 0) return absl::OkStatus();
    std::string needed;
    RETURN_IF_ERROR(source.SaveNeeded(needed));
    std::string part = EncodePart(state, needed);
    RETURN_IF_ERROR(WriteBytes(out, written, bedrock::BlobOf(part)));
    written += part.size();
    AppendNumber(table, begin);
    AppendNumber(table, written);
    parts.push_back(part.size());
    return absl::OkStatus();
  };
  // The reads are as those of Spool, so that whoever decodes a stretch calls
  // the decoders in the same way.
  absl::FixedArray<uint8_t> buffer(kSpoolBuffer);
  for (uint64_t position = 0; position < size;) {
    uint64_t left =
        std::min(size - position, spacing.bytes - (position - begin));
    ASSIGN_OR_RETURN(
        size_t count,
        source.Read(std::span<uint8_t>(buffer).first(
            static_cast<size_t>(std::min<uint64_t>(left, buffer.size())))));
    if (count == 0) {
      return absl::DataLossError(
          absl::StrCat("A stream ends after ", position, " bytes, not ", size));
    }
    position += count;
    if (position < size &&
        (position - begin == spacing.bytes ||
         IsDue(source, seconds(position) - begin_seconds, spacing.seconds))) {
      RETURN_IF_ERROR(finish_part());
      begin = position;
      begin_seconds = seconds(position);
      state.clear();
      size_t unread = 0;
      RETURN_IF_ERROR(source.Save(state, unread));
    }
  }
  RETURN_IF_ERROR(finish_part());
  AppendNumber(table, parts.size());
  RETURN_IF_ERROR(WriteBytes(out, written, bedrock::BlobOf(table)));
  parts.push_back(table.size());
  return parts;
}

absl::StatusOr<std::unique_ptr<const Bytes>> OpenWithCheckpoints(
    std::string directory, StreamOpener open, const Bytes &checkpoints,
    uint64_t size) {
  if (checkpoints.size() < kNumberBytes) return Damaged();
  uint64_t rows_end = checkpoints.size() - kNumberBytes;
  std::array<uint8_t, kNumberBytes> bytes;
  RETURN_IF_ERROR(checkpoints.ReadAt(rows_end, bytes));
  std::string text(bytes.begin(), bytes.end());
  Decoder decoder = {.left = text};
  uint64_t count = decoder.Number();
  if (count > rows_end / kRowBytes) return Damaged();
  return std::make_unique<CheckpointedBytes>(
      std::move(directory), Stream{.open = std::move(open),
                                   .checkpoints = checkpoints,
                                   .size = size,
                                   .count = count,
                                   .table = rows_end - count * kRowBytes});
}

}  // namespace refold
