// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_source.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/core/encoding.h"
#include "refold/window_reads.h"
#include "zlib.h"

namespace refold {
namespace {

constexpr size_t kInputBytes = size_t{64} * 1024;

// An error if `read` bytes of a stream made only `made`: it is full of empty
// blocks. What one reader of a stream has read is kept for the others, which
// follow by what it makes.
absl::Status CheckYield(uint64_t read, uint64_t made) {
  constexpr uint64_t kAlways = uint64_t{16} << 20;
  constexpr uint64_t kForEachByte = 16;
  if (read <= kAlways || (read - kAlways) / kForEachByte <= made) {
    return absl::OkStatus();
  }
  return absl::DataLossError("A Deflate stream makes next to nothing");
}

absl::Status DamagedCheckpoint() {
  return absl::DataLossError("A damaged checkpoint of a Deflate stream");
}

class ZlibInflate : public ByteSource {
 public:
  explicit ZlibInflate(std::unique_ptr<ByteSource> packed)
      : packed_(std::move(packed)), input_(kInputBytes) {}
  ~ZlibInflate() override { inflateEnd(&stream_); }

  absl::Status Init() {
    // Negative: without zlib's own header.
    if (inflateInit2(&stream_, -MAX_WBITS) != Z_OK) {
      return absl::ResourceExhaustedError("No memory for zlib");
    }
    return absl::OkStatus();
  }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (ended_ || out.empty()) return 0;
    out = out.first(std::min<size_t>(out.size(), size_t{1} << 30));
    stream_.next_out = out.data();
    stream_.avail_out = static_cast<uInt>(out.size());
    while (stream_.avail_out == out.size() && !ended_) {
      // Before more is read: zlib may hold the last bits, and have something to
      // make of them.
      int result = inflate(&stream_, Z_NO_FLUSH);
      if (result == Z_BUF_ERROR) {
        // It could do nothing.
        ASSIGN_OR_RETURN(size_t count, packed_->Read(input_));
        if (count == 0) return absl::DataLossError("A Deflate stream is cut");
        read_ += count;
        RETURN_IF_ERROR(CheckYield(read_, made_));
        stream_.next_in = input_.data();
        stream_.avail_in = static_cast<uInt>(count);
        continue;
      }
      if (result == Z_MEM_ERROR) {
        return absl::ResourceExhaustedError("No memory for zlib");
      }
      if (result != Z_OK && result != Z_STREAM_END) {
        return absl::DataLossError("A Deflate stream is damaged");
      }
      ended_ = result == Z_STREAM_END;
    }
    size_t count = out.size() - stream_.avail_out;
    made_ += count;
    return count;
  }

 private:
  std::unique_ptr<ByteSource> packed_;
  std::vector<uint8_t> input_;
  z_stream stream_{};
  uint64_t read_ = 0;
  uint64_t made_ = 0;
  bool ended_ = false;
};

// The first of the lengths or distances of a symbol, and how many bits of the
// stream are added to it.
struct Range {
  uint32_t base;
  unsigned extra;
};

constexpr unsigned kFirstLength = 257;
constexpr unsigned kLengths = 29;
constexpr unsigned kEndOfBlock = 256;

Range LengthOf(unsigned symbol, DeflateFormat format) {
  if (symbol < 8) return {.base = 3 + symbol, .extra = 0};
  // The last one is outside the pattern of the others.
  if (symbol == kLengths - 1) {
    return format == DeflateFormat::kDeflate ? Range{.base = 258, .extra = 0}
                                             : Range{.base = 3, .extra = 16};
  }
  unsigned extra = symbol / 4 - 1;
  return {.base = 3 + ((4 + symbol % 4) << extra), .extra = extra};
}

Range DistanceOf(unsigned symbol) {
  if (symbol < 4) return {.base = 1 + symbol, .extra = 0};
  unsigned extra = symbol / 2 - 1;
  return {.base = 1 + ((2 + symbol % 2) << extra), .extra = extra};
}

unsigned Reversed(unsigned code, unsigned length) {
  unsigned reversed = 0;
  for (unsigned i = 0; i < length; ++i) {
    reversed = reversed << 1 | (code >> i & 1);
  }
  return reversed;
}

}  // namespace

uint64_t DeflateWindow(DeflateFormat format) {
  return uint64_t{format == DeflateFormat::kDeflate ? 32U : 64U} << 10;
}

absl::StatusOr<std::unique_ptr<ByteSource>> OpenWithZlib(
    std::unique_ptr<ByteSource> packed) {
  auto source = std::make_unique<ZlibInflate>(std::move(packed));
  RETURN_IF_ERROR(source->Init());
  return source;
}

absl::Status DeflateSource::Code::Build(std::span<const uint8_t> lengths) {
  fast = {};
  counts = {};
  for (uint8_t length : lengths) ++counts[length];
  counts[0] = 0;
  std::array<unsigned, kMostBits + 2> next_code{};
  std::array<unsigned, kMostBits + 2> next_symbol{};
  for (unsigned length = 1; length <= kMostBits; ++length) {
    unsigned end = next_code[length] + counts[length];
    if (end > 1U << length) {
      return absl::DataLossError("A Deflate stream has an impossible code");
    }
    next_code[length + 1] = end << 1;
    next_symbol[length + 1] = next_symbol[length] + counts[length];
  }
  for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
    unsigned length = lengths[symbol];
    if (length == 0) continue;
    symbols[next_symbol[length]++] = static_cast<uint16_t>(symbol);
    unsigned code = next_code[length]++;
    if (length > kFastBits) continue;
    for (size_t i = Reversed(code, length); i < fast.size();
         i += size_t{1} << length) {
      fast[i] = {.symbol = static_cast<uint16_t>(symbol),
                 .length = static_cast<uint8_t>(length)};
    }
  }
  return absl::OkStatus();
}

void DeflateSource::Code::Save(std::string &state) const {
  // By symbol, and 0 for one without a code.
  size_t front = state.size();
  state.append(symbols.size(), '\0');
  size_t next = 0;
  for (size_t length = 1; length < counts.size(); ++length) {
    for (uint16_t symbol : std::span(symbols).subspan(next, counts[length])) {
      state[front + symbol] = static_cast<char>(length);
    }
    next += counts[length];
  }
}

absl::Status DeflateSource::Code::Restore(Decoder &state) {
  std::string_view text = state.Bytes(symbols.size());
  std::vector<uint8_t> lengths(text.begin(), text.end());
  if (text.empty() || absl::c_any_of(lengths, [](uint8_t length) {
        return length > kMostBits;
      })) {
    return DamagedCheckpoint();
  }
  return Build(lengths);
}

DeflateSource::DeflateSource(DeflateFormat format, uint64_t size,
                             std::unique_ptr<ByteSource> packed,
                             std::span<CheckpointMeter> meters)
    : format_(format),
      size_(size),
      packed_(std::move(packed)),
      meters_(meters),
      window_(DeflateWindow(format)),
      input_(kInputBytes) {
  for (CheckpointMeter &meter : meters_) meter.OnState(0, kDeflateStateBytes);
}

absl::Status DeflateSource::Save(std::string &state, size_t & /*unread*/) {
  RETURN_IF_ERROR(SaveInput(
      *packed_,
      std::span(input_).subspan(input_begin_, input_end_ - input_begin_),
      state));
  for (uint64_t number : {position_, bits_, uint64_t{bit_count_},
                          uint64_t{static_cast<uint8_t>(part_)},
                          uint64_t{last_block_}, uint64_t{stored_left_},
                          uint64_t{match_left_}, uint64_t{match_distance_}}) {
    AppendNumber(state, number);
  }
  if (part_ == Part::kCoded) {
    literals_.Save(state);
    distances_.Save(state);
  }
  if (!reads_.has_value()) {
    ASSIGN_OR_RETURN(reads_, WindowReads::Create(window_.size()));
  }
  reads_->Begin(position_);
  return absl::OkStatus();
}

absl::Status DeflateSource::SaveNeeded(std::string &needed) {
  RETURN_IF_ERROR(packed_->SaveNeeded(needed));
  if (reads_.has_value()) reads_->Save(needed);
  return absl::OkStatus();
}

absl::Status DeflateSource::Restore(Decoder &state, Decoder &needed) {
  ASSIGN_OR_RETURN(std::string_view unread,
                   RestoreInput(*packed_, state, needed));
  if (unread.size() > input_.size()) return DamagedCheckpoint();
  absl::c_copy(unread, input_.begin());
  input_begin_ = 0;
  input_end_ = unread.size();
  // Counted from here: what is made in all is only more.
  read_ = 0;

  position_ = state.Number();
  bits_ = state.Number();
  bit_count_ = state.Number32();
  uint64_t part = state.Number();
  last_block_ = state.Number() != 0;
  stored_left_ = state.Number32();
  match_left_ = state.Number32();
  match_distance_ = state.Number32();
  // Fill leaves at most 7 bits more than it was asked for.
  constexpr unsigned kMostBuffered = 32 + 7;
  if (!state.ok || position_ > size_ || bit_count_ > kMostBuffered ||
      part > static_cast<uint8_t>(Part::kEnd) || match_distance_ > position_ ||
      match_distance_ > window_.size()) {
    return DamagedCheckpoint();
  }
  part_ = static_cast<Part>(part);
  if (part_ == Part::kCoded) {
    RETURN_IF_ERROR(literals_.Restore(state));
    RETURN_IF_ERROR(distances_.Restore(state));
  }
  return RestoreWindow(needed, position_, window_.size(), window_);
}

absl::StatusOr<size_t> DeflateSource::Read(std::span<uint8_t> out) {
  size_t made = 0;
  while (made == 0 && part_ != Part::kEnd && !out.empty()) {
    ASSIGN_OR_RETURN(made, Step(out));
  }
  return made;
}

absl::StatusOr<size_t> DeflateSource::Step(std::span<uint8_t> out) {
  if (part_ == Part::kHeader) {
    if (last_block_) {
      part_ = Part::kEnd;
      return 0;
    }
    RETURN_IF_ERROR(ReadHeader());
    return 0;
  }
  // One byte past the end is enough to tell that the size is wrong.
  if (position_ == size_) {
    std::array<uint8_t, 1> more{};
    ASSIGN_OR_RETURN(size_t count, part_ == Part::kStored
                                       ? CopyStored(more)
                                       : DecodeSymbols(more));
    if (count == 0) return 0;
    return absl::DataLossError("A Deflate stream is too long");
  }
  out = out.first(
      static_cast<size_t>(std::min<uint64_t>(out.size(), size_ - position_)));
  return part_ == Part::kStored ? CopyStored(out) : DecodeSymbols(out);
}

absl::Status DeflateSource::ReadHeader() {
  ASSIGN_OR_RETURN(uint32_t header, Bits(3));
  last_block_ = (header & 1) != 0;
  switch (header >> 1) {
    case 0: {
      ASSIGN_OR_RETURN(uint32_t padding, Bits(bit_count_ % 8));
      static_cast<void>(padding);
      ASSIGN_OR_RETURN(uint32_t length, Bits(16));
      ASSIGN_OR_RETURN(uint32_t inverse, Bits(16));
      if ((length ^ inverse) != 0xFFFF) {
        return absl::DataLossError("A stored Deflate block has no length");
      }
      stored_left_ = length;
      part_ = Part::kStored;
      return absl::OkStatus();
    }
    case 1: {
      std::array<uint8_t, 288> lengths{};
      lengths.fill(8);
      absl::c_fill(std::span(lengths).subspan<144, 112>(), uint8_t{9});
      absl::c_fill(std::span(lengths).subspan<256, 24>(), uint8_t{7});
      std::array<uint8_t, 32> distances{};
      distances.fill(5);
      RETURN_IF_ERROR(literals_.Build(lengths));
      RETURN_IF_ERROR(distances_.Build(distances));
      part_ = Part::kCoded;
      return absl::OkStatus();
    }
    case 2:
      part_ = Part::kCoded;
      return ReadCodes();
    default:
      return absl::DataLossError("A Deflate block of an unknown type");
  }
}

absl::Status DeflateSource::ReadCodes() {
  constexpr std::array<uint8_t, 19> kOrder = {
      16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  ASSIGN_OR_RETURN(uint32_t literals, Bits(5));
  ASSIGN_OR_RETURN(uint32_t distances, Bits(5));
  ASSIGN_OR_RETURN(uint32_t code_lengths, Bits(4));
  literals += 257;
  distances += 1;
  if (literals > 286) {
    return absl::DataLossError("A Deflate block has too many symbols");
  }
  std::array<uint8_t, 19> order_lengths{};
  for (uint8_t symbol : std::span(kOrder).first(code_lengths + 4)) {
    ASSIGN_OR_RETURN(uint32_t length, Bits(3));
    order_lengths[symbol] = static_cast<uint8_t>(length);
  }
  RETURN_IF_ERROR(literals_.Build(order_lengths));
  std::vector<uint8_t> lengths;
  while (lengths.size() < literals + distances) {
    ASSIGN_OR_RETURN(unsigned symbol, Symbol(literals_));
    if (symbol < 16) {
      lengths.push_back(static_cast<uint8_t>(symbol));
      continue;
    }
    if (symbol == 16 && lengths.empty()) {
      return absl::DataLossError("A Deflate block repeats nothing");
    }
    uint8_t repeated = symbol == 16 ? lengths.back() : uint8_t{0};
    ASSIGN_OR_RETURN(uint32_t more, Bits(symbol == 16   ? 2
                                         : symbol == 17 ? 3
                                                        : 7));
    lengths.insert(lengths.end(), more + (symbol == 18 ? 11 : 3), repeated);
  }
  if (lengths.size() > literals + distances) {
    return absl::DataLossError("A Deflate block repeats too much");
  }
  RETURN_IF_ERROR(literals_.Build(std::span(lengths).first(literals)));
  return distances_.Build(std::span(lengths).subspan(literals));
}

absl::StatusOr<size_t> DeflateSource::CopyStored(std::span<uint8_t> out) {
  if (stored_left_ == 0) {
    part_ = Part::kHeader;
    return 0;
  }
  size_t count = std::min<size_t>(out.size(), stored_left_);
  for (uint8_t &byte : out.first(count)) {
    ASSIGN_OR_RETURN(uint32_t bits, Bits(8));
    byte = static_cast<uint8_t>(bits);
    window_[position_++ % window_.size()] = byte;
  }
  stored_left_ -= static_cast<uint32_t>(count);
  return count;
}

absl::StatusOr<size_t> DeflateSource::DecodeSymbols(std::span<uint8_t> out) {
  size_t made = 0;
  while (made < out.size()) {
    if (match_left_ > 0) {
      made += CopyMatch(out.subspan(made));
      continue;
    }
    ASSIGN_OR_RETURN(unsigned symbol, Symbol(literals_));
    if (symbol == kEndOfBlock) {
      part_ = Part::kHeader;
      break;
    }
    if (symbol > kEndOfBlock) {
      RETURN_IF_ERROR(BeginMatch(symbol));
      continue;
    }
    out[made++] = static_cast<uint8_t>(symbol);
    window_[position_++ % window_.size()] = static_cast<uint8_t>(symbol);
  }
  return made;
}

absl::Status DeflateSource::BeginMatch(unsigned symbol) {
  symbol -= kFirstLength;
  if (symbol >= kLengths) {
    return absl::DataLossError("A Deflate stream has an unknown length");
  }
  Range length = LengthOf(symbol, format_);
  ASSIGN_OR_RETURN(uint32_t more_length, Bits(length.extra));
  ASSIGN_OR_RETURN(unsigned distance_symbol, Symbol(distances_));
  if (distance_symbol >= (format_ == DeflateFormat::kDeflate ? 30 : 32)) {
    return absl::DataLossError("A Deflate stream has an unknown distance");
  }
  Range distance = DistanceOf(distance_symbol);
  ASSIGN_OR_RETURN(uint32_t more_distance, Bits(distance.extra));
  match_left_ = length.base + more_length;
  match_distance_ = distance.base + more_distance;
  if (match_distance_ > position_) {
    return absl::DataLossError("A Deflate stream reads before its start");
  }
  return absl::OkStatus();
}

size_t DeflateSource::CopyMatch(std::span<uint8_t> out) {
  size_t count = std::min<size_t>(out.size(), match_left_);
  out = out.first(count);
  uint64_t from = position_ - match_distance_;
  for (size_t i = 0; i < count; ++i) {
    out[i] = window_[(from + i) % window_.size()];
    window_[(position_ + i) % window_.size()] = out[i];
  }
  for (CheckpointMeter &meter : meters_) {
    // What was copied is what was read.
    meter.OnRead(position_, match_distance_, out);
  }
  if (reads_.has_value()) reads_->OnRead(position_, match_distance_, out);
  position_ += count;
  match_left_ -= static_cast<uint32_t>(count);
  return count;
}

absl::Status DeflateSource::Fill(unsigned count) {
  while (bit_count_ < count) {
    if (input_begin_ == input_end_) {
      ASSIGN_OR_RETURN(input_end_, packed_->Read(input_));
      input_begin_ = 0;
      if (input_end_ == 0) return absl::OkStatus();
      read_ += input_end_;
      RETURN_IF_ERROR(CheckYield(read_, position_));
    }
    bits_ |= uint64_t{input_[input_begin_++]} << bit_count_;
    bit_count_ += 8;
  }
  return absl::OkStatus();
}

absl::StatusOr<uint32_t> DeflateSource::Bits(unsigned count) {
  RETURN_IF_ERROR(Fill(count));
  if (bit_count_ < count) {
    return absl::DataLossError("A Deflate stream is cut");
  }
  uint32_t value = static_cast<uint32_t>(bits_ & ((uint64_t{1} << count) - 1));
  bits_ >>= count;
  bit_count_ -= count;
  return value;
}

absl::StatusOr<unsigned> DeflateSource::Symbol(const Code &code) {
  RETURN_IF_ERROR(Fill(Code::kMostBits));
  Code::Entry entry = code.fast[bits_ % code.fast.size()];
  if (entry.length > 0) {
    RETURN_IF_ERROR(Bits(entry.length).status());
    return entry.symbol;
  }
  // The codes of each length are consecutive numbers.
  unsigned prefix = 0;
  unsigned first = 0;
  unsigned index = 0;
  for (unsigned length = 1; length <= Code::kMostBits; ++length) {
    prefix = prefix << 1 | (bits_ >> (length - 1) & 1);
    unsigned count = code.counts[length];
    if (prefix < first + count) {
      RETURN_IF_ERROR(Bits(length).status());
      return code.symbols[index + (prefix - first)];
    }
    index += count;
    first = (first + count) << 1;
  }
  return absl::DataLossError("A Deflate stream has an unknown code");
}

}  // namespace refold
