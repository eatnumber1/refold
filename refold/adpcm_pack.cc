// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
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
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of packed sound");
}

class AdpcmRebuilder : public ChunkRebuilder {
 public:
  explicit AdpcmRebuilder(std::shared_ptr<const ChunkTable> table)
      : table_(std::move(table)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    uint64_t size = table_->chunks()[index].packed_size;
    if (size % kAdpcmFrameBytes != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
    return ReadAdpcmChunk(record, size / kAdpcmFrameBytes);
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
};

class AdpcmMaker : public Function {
 public:
  std::string_view name() const override { return "adpcm"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) return Damaged();
    // A record has all that the sound is made from, so there are no contents.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> nothing, Join({}));
    ASSIGN_OR_RETURN(std::shared_ptr<const ChunkTable> table,
                     ChunkTable::Open(nothing, std::move(inputs[0])));
    if (!table->file_record().empty()) return Damaged();
    return RebuiltChunks(table, std::make_unique<AdpcmRebuilder>(table), kept_);
  }

 private:
  // The sounds of a few files.
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{16} << 20);
};

struct Part {
  std::vector<uint8_t> frames;
  absl::StatusOr<std::string> record;
};

}  // namespace

absl::Status WriteAdpcm(const AdpcmPackOptions &options, const Bytes &frames,
                        const bedrock::FileDescriptor &out) {
  if (frames.size() == 0 || frames.size() % kAdpcmFrameBytes != 0 ||
      options.chunk_frames == 0 || options.chunk_frames > kMostAdpcmFrames) {
    return absl::InvalidArgumentError("No frames of packed sound");
  }
  // Chunks have nothing to do with each other, and each takes long.
  size_t workers = std::clamp(std::thread::hardware_concurrency(), 1U, 16U);
  ChunkTableWriter table(out);
  for (uint64_t offset = 0; offset < frames.size();) {
    std::vector<Part> parts;
    while (parts.size() < workers && offset < frames.size()) {
      Part &part = parts.emplace_back();
      part.frames.resize(std::min<uint64_t>(
          options.chunk_frames * kAdpcmFrameBytes, frames.size() - offset));
      RETURN_IF_ERROR(frames.ReadAt(offset, part.frames));
      offset += part.frames.size();
    }
    std::vector<std::thread> threads;
    for (Part &part : parts) {
      threads.emplace_back(
          [&part] { part.record = WriteAdpcmChunk(part.frames); });
    }
    for (std::thread &thread : threads) thread.join();
    for (const Part &part : parts) {
      RETURN_IF_ERROR(part.record.status());
      RETURN_IF_ERROR(table.Add(0, 0, part.frames, *part.record));
    }
  }
  return table.Finish("").status();
}

std::shared_ptr<const Function> AdpcmFunction() {
  return std::make_shared<AdpcmMaker>();
}

}  // namespace refold
