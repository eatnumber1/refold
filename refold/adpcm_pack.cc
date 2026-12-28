// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/adpcm_model.h"
#include "refold/adx_model.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/shared_blocks.h"
#include "refold/sound_model.h"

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
  FrameRebuilder(std::shared_ptr<const ChunkTable> table, size_t frame_bytes,
                 size_t together, ReadChunk read)
      : table_(std::move(table)),
        frame_bytes_(frame_bytes),
        together_(together),
        read_(std::move(read)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_->ChunkAt(index));
    uint64_t size = chunk.packed_size;
    if (size % (frame_bytes_ * together_) != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(chunk));
    return read_(record, size / frame_bytes_);
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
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

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) return Damaged();
    // A record has all that the sound is made from, so there are no contents.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> nothing, Join({}));
    ASSIGN_OR_RETURN(std::shared_ptr<const ChunkTable> table,
                     ChunkTable::Open(nothing, std::move(inputs[0])));
    std::unique_ptr<FrameRebuilder> rebuilder;
    if (is_adx_) {
      ASSIGN_OR_RETURN(AdxFormat format, FormatOf(table->file_record()));
      rebuilder = std::make_unique<FrameRebuilder>(
          table, kAdxFrameBytes, format.channels,
          [format](std::string_view record, size_t count) {
            return ReadAdxChunk(format, record, count);
          });
    } else {
      if (!table->file_record().empty()) return Damaged();
      rebuilder = std::make_unique<FrameRebuilder>(
          table, kAdpcmFrameBytes, /*together=*/1,
          [](std::string_view record, size_t count) {
            return ReadAdpcmChunk(record, count);
          });
    }
    return RebuiltChunks(table, std::move(rebuilder), kept_);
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
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{16} << 20);
};

struct Part {
  std::vector<uint8_t> frames;
  absl::StatusOr<std::string> record;
};

// Chunks of `chunk_bytes`, each with the record that `write` makes of it.
absl::Status WriteChunks(
    const Bytes &frames, uint64_t chunk_bytes, std::string_view file_record,
    const std::function<absl::StatusOr<std::string>(std::span<const uint8_t>)>
        &write,
    const bedrock::FileDescriptor &out) {
  // Chunks have nothing to do with each other, and each takes long.
  size_t workers = std::clamp(std::thread::hardware_concurrency(), 1U, 16U);
  ChunkTableWriter table(out);
  for (uint64_t offset = 0; offset < frames.size();) {
    std::vector<Part> parts;
    while (parts.size() < workers && offset < frames.size()) {
      Part &part = parts.emplace_back();
      part.frames.resize(std::min(chunk_bytes, frames.size() - offset));
      RETURN_IF_ERROR(frames.ReadAt(offset, part.frames));
      offset += part.frames.size();
    }
    std::vector<std::thread> threads;
    for (Part &part : parts) {
      threads.emplace_back(
          [&part, &write] { part.record = write(part.frames); });
    }
    for (std::thread &thread : threads) thread.join();
    for (const Part &part : parts) {
      RETURN_IF_ERROR(part.record.status());
      RETURN_IF_ERROR(table.Add(0, 0, part.frames, *part.record));
    }
  }
  return table.Finish(file_record).status();
}

absl::Status NoFrames() {
  return absl::InvalidArgumentError("No frames of packed sound");
}

}  // namespace

absl::Status WriteAdpcm(const AdpcmPackOptions &options, const Bytes &frames,
                        const bedrock::FileDescriptor &out) {
  if (frames.size() == 0 || frames.size() % kAdpcmFrameBytes != 0 ||
      options.chunk_frames == 0 || options.chunk_frames > kMostAdpcmFrames) {
    return NoFrames();
  }
  return WriteChunks(
      frames, options.chunk_frames * kAdpcmFrameBytes, /*file_record=*/"",
      [](std::span<const uint8_t> chunk) { return WriteAdpcmChunk(chunk); },
      out);
}

absl::Status WriteAdx(const AdpcmPackOptions &options, const AdxFormat &format,
                      const Bytes &frames, const bedrock::FileDescriptor &out) {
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
      frames, options.chunk_frames * kAdxFrameBytes, file_record,
      [&format](std::span<const uint8_t> chunk) {
        return WriteAdxChunk(format, chunk);
      },
      out);
}

std::shared_ptr<const Function> AdpcmFunction() {
  return std::make_shared<FrameMaker>(/*is_adx=*/false);
}

std::shared_ptr<const Function> AdxFunction() {
  return std::make_shared<FrameMaker>(/*is_adx=*/true);
}

}  // namespace refold
