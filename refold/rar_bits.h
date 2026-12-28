// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the packed files of all versions of RAR from 2.9 on are read with.
#ifndef REFOLD_RAR_BITS_H_
#define REFOLD_RAR_BITS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"

namespace refold {

// kDataLoss.
absl::Status NotPackedByRar();

// Takes bits and bytes off a packed file, the highest bit of a byte first.
class RarInput {
 public:
  // `source` must outlive it.
  explicit RarInput(ByteSource &source) : source_(source), buffer_(kBuffer) {}

  // The next bits, zeros behind the end, which Skip() finds out. At most 16.
  uint32_t Peek(uint32_t count) {
    while (bit_count_ < count) {
      bits_ = bits_ << 8 | NextByte();
      bit_count_ += 8;
    }
    return static_cast<uint32_t>(bits_ >> (bit_count_ - count)) &
           ((1U << count) - 1);
  }
  absl::Status Skip(uint32_t count) {
    Peek(count);
    bit_count_ -= count;
    return status();
  }
  // At most 32.
  absl::StatusOr<uint32_t> Take(uint32_t count);

  // Skips the bits that are left of a byte and returns them.
  struct Bits {
    uint32_t value = 0;
    uint32_t count = 0;
  };
  Bits SkipToByte();

  // For whoever cannot hear of an error; status() has it.
  uint8_t Byte() {
    uint32_t value = Peek(8);
    bit_count_ -= 8;
    return static_cast<uint8_t>(value);
  }
  absl::Status status() const {
    if (8 * missing_ > bit_count_) return End();
    return absl::OkStatus();
  }

  // Where the next bit is, from some place on that is the same until the input
  // goes.
  uint64_t position() const { return 8 * bytes_ - bit_count_; }

  // As those of ByteSource, with those of the source.
  absl::Status Save(std::string &state) const;
  absl::Status Restore(Decoder &state, Decoder &needed);

 private:
  static constexpr size_t kBuffer = size_t{64} << 10;

  absl::Status End() const;
  uint8_t NextByte() {
    if (next_ == end_) Fill();
    ++bytes_;
    if (next_ == end_) {
      ++missing_;
      return 0;
    }
    return buffer_[next_++];
  }
  void Fill();

  ByteSource &source_;
  std::vector<uint8_t> buffer_;
  size_t next_ = 0;
  size_t end_ = 0;
  absl::Status status_;
  uint64_t bits_ = 0;
  uint64_t bit_count_ = 0;
  uint64_t bytes_ = 0;
  // How many bytes behind the end were taken for zeros.
  uint64_t missing_ = 0;
};

// The longest that RAR gives a symbol.
inline constexpr uint32_t kRarLongestCode = 15;

// A prefix code, by the next 15 bits: a symbol and its length.
class RarPrefixCode {
 public:
  // From the length of each symbol, 0 for those that it does not have.
  absl::Status Init(std::span<const uint8_t> lengths);
  absl::StatusOr<size_t> Next(RarInput &input) const {
    Entry entry = entries_[input.Peek(kRarLongestCode)];
    if (entry.length == 0) return NotPackedByRar();
    absl::Status status = input.Skip(entry.length);
    if (!status.ok()) return status;
    return entry.symbol;
  }

 private:
  struct Entry {
    uint16_t symbol = 0;
    // 0 if no symbol begins with these bits.
    uint16_t length = 0;
  };
  std::vector<Entry> entries_;
};

}  // namespace refold

#endif  // REFOLD_RAR_BITS_H_
