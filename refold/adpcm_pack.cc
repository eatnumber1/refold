// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "refold/adpcm_model.h"
#include "refold/adx_model.h"
#include "refold/chunk_table.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/in_order.h"
#include "refold/shared_blocks.h"
#include "refold/sound_model.h"
#include "ringwork/co.h"

namespace refold {
namespace {

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of packed sound");
}

// Makes so many frames from a chunk's record.
using ReadChunk = std::function<absl::StatusOr<std::vector<uint8_t>>(
    std::string_view record, size_t count)>;

class FrameRebuilder : public ChunkRebuilder {
 public:
  // Frames come in groups of `together`, one of each channel.
  FrameRebuilder(const ChunkTable &table, size_t frame_bytes, size_t together,
                 ReadChunk read)
      : table_(table),
        frame_bytes_(frame_bytes),
        together_(together),
        read_(std::move(read)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    uint64_t size = chunk.packed_size;
    if (size % (frame_bytes_ * together_) != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    return read_(record, size / frame_bytes_);
  }

 private:
  const ChunkTable &table_;
  const size_t frame_bytes_;
  const size_t together_;
  const ReadChunk read_;
};

class FrameMaker : public Function {
 public:
  explicit FrameMaker(bool is_adx) : is_adx_(is_adx) {}

  std::string_view name() const override { return is_adx_ ? "adx" : "adpcm"; }
  uint32_t version() const override { return 2; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) return Damaged();
    // A record has all that the sound is made from, so there are no contents.
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(/*contents=*/nullptr, *inputs[0]));
    std::unique_ptr<FrameRebuilder> rebuilder;
    if (is_adx_) {
      ASSIGN_OR_RETURN(AdxFormat format, FormatOf(table->file_record()));
      rebuilder = std::make_unique<FrameRebuilder>(
          *table, kAdxFrameBytes, format.channels,
          [format](std::string_view record, size_t count) {
            return ReadAdxChunk(format, record, count);
          });
    } else {
      if (!table->file_record().empty()) return Damaged();
      rebuilder = std::make_unique<FrameRebuilder>(
          *table, kAdpcmFrameBytes, /*together=*/1,
          [](std::string_view record, size_t count) {
            return ReadAdpcmChunk(record, count);
          });
    }
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  static absl::StatusOr<AdxFormat> FormatOf(std::string_view record) {
    Decoder decoder = {.left = record};
    uint64_t channels = decoder.ShortNumber();
    uint64_t last = decoder.ShortNumber();
    uint64_t before = decoder.ShortNumber();
    constexpr uint64_t kMost = std::numeric_limits<uint16_t>::max();
    if (!decoder.ok || !decoder.left.empty() || channels == 0 ||
        channels > kMostSoundChannels || last > kMost || before > kMost) {
      return Damaged();
    }
    return AdxFormat{.channels = static_cast<uint32_t>(channels),
                     .last = static_cast<int16_t>(last),
                     .before = static_cast<int16_t>(before)};
  }

  const bool is_adx_;
  // The sounds of a few files.
  mutable SharedBlocks kept_{uint64_t{16} << 20};
};

// About what a chunk takes while it is packed.
constexpr uint64_t kChunkMemory = uint64_t{24} << 20;

using ChunkWriter =
    absl::FunctionRef<absl::StatusOr<std::string>(std::span<const uint8_t>)>;

// For PackInOrder. Chunks have nothing to do with each other.
class ChunkPacker {
 public:
  struct Part {
    std::vector<uint8_t> frames;
    absl::StatusOr<std::string> record;
  };

  ChunkPacker(Computing &computing, const Bytes &frames, uint64_t chunk_bytes,
              ChunkWriter write, const bedrock::FileDescriptor &out)
      : computing_(computing),
        frames_(frames),
        chunk_bytes_(chunk_bytes),
        write_(write),
        table_(out) {}

  absl::StatusOr<std::optional<Part>> Read() {
    if (offset_ == frames_.size()) return std::nullopt;
    Part part;
    part.frames.resize(std::min(chunk_bytes_, frames_.size() - offset_));
    RETURN_IF_ERROR(frames_.ReadAt(offset_, part.frames));
    offset_ += part.frames.size();
    return part;
  }

  co::Co<absl::Status> Pack(Part &part) {
    co_return co_await computing_.Pack(
        kChunkMemory, [&] { part.record = write_(part.frames); });
  }

  absl::Status Write(Part &part) {
    RETURN_IF_ERROR(part.record.status());
    return table_.Add(0, 0, part.frames, *part.record);
  }

  // After the last chunk.
  absl::Status Finish(std::string_view file_record) {
    return table_.Finish(file_record).status();
  }

 private:
  Computing &computing_;
  const Bytes &frames_;
  const uint64_t chunk_bytes_;
  const ChunkWriter write_;
  uint64_t offset_ = 0;
  ChunkTableWriter table_;
};

// Chunks of `chunk_bytes`, each with the record that `write` makes of it.
absl::Status WriteChunks(Computing &computing, const Bytes &frames,
                         uint64_t chunk_bytes, std::string_view file_record,
                         ChunkWriter write,
                         const bedrock::FileDescriptor &out) {
  ChunkPacker packer(computing, frames, chunk_bytes, write, out);
  RETURN_IF_ERROR(
      PackInOrder(computing, computing.PartsAtOnce(kChunkMemory), packer));
  return packer.Finish(file_record);
}

absl::Status NoFrames() {
  return absl::InvalidArgumentError("No frames of packed sound");
}

}  // namespace

absl::Status WriteAdpcm(Computing &computing, const AdpcmPackOptions &options,
                        const Bytes &frames,
                        const bedrock::FileDescriptor &out) {
  if (frames.size() == 0 || frames.size() % kAdpcmFrameBytes != 0 ||
      options.chunk_frames == 0 || options.chunk_frames > kMostAdpcmFrames) {
    return NoFrames();
  }
  return WriteChunks(
      computing, frames, options.chunk_frames * kAdpcmFrameBytes,
      /*file_record=*/"",
      [](std::span<const uint8_t> chunk) { return WriteAdpcmChunk(chunk); },
      out);
}

absl::Status WriteAdx(Computing &computing, const AdpcmPackOptions &options,
                      const AdxFormat &format, const Bytes &frames,
                      const bedrock::FileDescriptor &out) {
  if (format.channels == 0 || format.channels > kMostSoundChannels ||
      frames.size() == 0 ||
      frames.size() % (format.channels * kAdxFrameBytes) != 0 ||
      options.chunk_frames == 0 || options.chunk_frames > kMostAdxFrames ||
      options.chunk_frames % format.channels != 0) {
    return NoFrames();
  }
  std::string file_record;
  AppendShortNumber(file_record, format.channels);
  AppendShortNumber(file_record, static_cast<uint16_t>(format.last));
  AppendShortNumber(file_record, static_cast<uint16_t>(format.before));
  return WriteChunks(
      computing, frames, options.chunk_frames * kAdxFrameBytes, file_record,
      [&format](std::span<const uint8_t> chunk) {
        return WriteAdxChunk(format, chunk);
      },
      out);
}

std::unique_ptr<const Function> AdpcmFunction() {
  return std::make_unique<FrameMaker>(/*is_adx=*/false);
}

std::unique_ptr<const Function> AdxFunction() {
  return std::make_unique<FrameMaker>(/*is_adx=*/true);
}

}  // namespace refold
