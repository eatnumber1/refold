// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_padding.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

// A lagged Fibonacci generator: each word is the exclusive or of the words 521
// and 32 before it.
constexpr size_t kLongLag = 521;
constexpr size_t kShortLag = 32;
constexpr size_t kSeedWords = 17;
constexpr int kSkippedRounds = 4;

using State = std::array<uint32_t, kLongLag>;

void Advance(State &state) {
  for (size_t i = 0; i < kShortLag; ++i) {
    state[i] ^= state[i + kLongLag - kShortLag];
  }
  for (size_t i = kShortLag; i < kLongLag; ++i) {
    state[i] ^= state[i - kShortLag];
  }
}

State FirstState(uint32_t seed, uint32_t number) {
  State state;
  uint32_t random = (seed * 0x0260BCD5U) ^ (number * 0x1EF29123U);
  for (size_t i = 0; i < kSeedWords; ++i) {
    uint32_t word = 0;
    for (int bit = 0; bit < 32; ++bit) {
      random = random * 0x5D588B65U + 1;
      word = (word >> 1) | (random & 0x80000000U);
    }
    state[i] = word;
  }
  state[kSeedWords - 1] ^= (state[0] >> 9) ^ (state[kSeedWords - 1] << 23);
  for (size_t i = kSeedWords; i < kLongLag; ++i) {
    state[i] = (state[i - kSeedWords] << 23) ^
               (state[i - kSeedWords + 1] >> 9) ^ state[i - 1];
  }
  for (int i = 0; i < kSkippedRounds; ++i) Advance(state);
  return state;
}

class Padding : public Bytes {
 public:
  Padding(std::shared_ptr<const DiscPadding> padding, uint64_t offset,
          uint64_t size)
      : padding_(std::move(padding)), offset_(offset), size_(size) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    padding_->Read(offset_ + offset, out);
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<const DiscPadding> padding_;
  uint64_t offset_;
  uint64_t size_;
};

}  // namespace

uint32_t PaddingSeed(std::span<const uint8_t, kPaddingSeedBytes> header) {
  // The sums are of bytes, and lose what does not fit.
  uint32_t third = (uint32_t{header[3]} + header[2]) & 0xFF;
  uint32_t fourth = (uint32_t{header[0]} + header[1]) & 0xFF;
  uint32_t id = (uint32_t{header[2]} << 24) | (uint32_t{header[1]} << 16) |
                (third << 8) | fourth;
  return id ^ header[6];
}

void MakePadding(uint32_t seed, uint32_t number,
                 std::span<uint8_t, kPaddingStretch> out) {
  State state = FirstState(seed, number);
  for (size_t at = 0; at < out.size(); Advance(state)) {
    for (size_t i = 0; i < kLongLag && at < out.size(); ++i, at += 4) {
      uint32_t word = state[i];
      out[at] = static_cast<uint8_t>(word >> 24);
      // The original shifts by 18, where 16 would be expected.
      out[at + 1] = static_cast<uint8_t>(word >> 18);
      out[at + 2] = static_cast<uint8_t>(word >> 8);
      out[at + 3] = static_cast<uint8_t>(word);
    }
  }
}

void DiscPadding::Read(uint64_t offset, std::span<uint8_t> out) const {
  absl::MutexLock lock(mutex_);
  while (!out.empty()) {
    uint64_t number = offset / kPaddingStretch;
    if (number_ != number) {
      MakePadding(seed_, static_cast<uint32_t>(number), stretch_);
      number_ = number;
    }
    size_t from = static_cast<size_t>(offset % kPaddingStretch);
    size_t count = std::min(out.size(), kPaddingStretch - from);
    std::ranges::copy(std::span(stretch_).subspan(from, count), out.begin());
    out = out.subspan(count);
    offset += count;
  }
}

std::shared_ptr<const Bytes> PaddingBytes(
    std::shared_ptr<const DiscPadding> padding, uint64_t offset,
    uint64_t size) {
  return std::make_shared<Padding>(std::move(padding), offset, size);
}

}  // namespace refold
