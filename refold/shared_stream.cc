// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_stream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"

namespace refold {

class SharedStream::Reader : public ByteSource {
 public:
  Reader(SharedStream &stream, size_t index) : stream_(stream), index_(index) {}
  ~Reader() override;

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (position() == stream_.size_ || out.empty()) return 0;
    if (position() == stream_.end_) RETURN_IF_ERROR(stream_.ReadChunk());
    uint64_t from = position() - stream_.begin_;
    std::span<const uint8_t> chunk =
        std::span(stream_.chunks_[from / stream_.chunk_])
            .subspan(from % stream_.chunk_);
    size_t count = std::min(out.size(), chunk.size());
    absl::c_copy(chunk.first(count), out.begin());
    position() += count;
    stream_.DropChunks();
    return count;
  }

 private:
  uint64_t &position() { return stream_.positions_[index_]; }

  SharedStream &stream_;
  size_t index_;
};

SharedStream::Reader::~Reader() {
  position() = stream_.size_;
  stream_.DropChunks();
}

SharedStream::SharedStream(const bedrock::FileDescriptor &file, uint64_t offset,
                           uint64_t size, size_t chunk)
    : source_(file, offset, size), size_(size), chunk_(chunk) {}

std::unique_ptr<ByteSource> SharedStream::NewReader() {
  positions_.push_back(0);
  return std::make_unique<Reader>(*this, positions_.size() - 1);
}

void SharedStream::UpdateHash() {
  while (hashed_ < end_) {
    uint64_t from = hashed_ - begin_;
    std::span<const uint8_t> chunk = chunks_[from / chunk_];
    hash_.Update(chunk);
    hashed_ += chunk.size();
  }
  DropChunks();
}

absl::StatusOr<std::string> SharedStream::HashWhole() {
  UpdateHash();
  while (end_ < size_) {
    RETURN_IF_ERROR(ReadChunk());
    UpdateHash();
  }
  return hash_.Hex();
}

absl::Status SharedStream::ReadChunk() {
  std::vector<uint8_t> chunk(
      static_cast<size_t>(std::min<uint64_t>(chunk_, size_ - end_)));
  RETURN_IF_ERROR(ReadUpTo(source_, chunk).status());
  end_ += chunk.size();
  chunks_.push_back(std::move(chunk));
  return absl::OkStatus();
}

void SharedStream::DropChunks() {
  uint64_t slowest = hashed_;
  for (uint64_t position : positions_) slowest = std::min(slowest, position);
  while (!chunks_.empty() && begin_ + chunks_.front().size() <= slowest) {
    begin_ += chunks_.front().size();
    chunks_.pop_front();
  }
}

}  // namespace refold
