// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/byte_source.h"
#include "refold/rar3_filters.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The farthest that a distance reaches.
constexpr uint64_t kWindow = uint64_t{4} << 20;
constexpr uint64_t kRing = 2 * kWindow;
// How much is unpacked before some is handed out.
constexpr uint64_t kStep = uint64_t{64} << 10;

constexpr size_t kLongestCode = 15;
constexpr size_t kLengthSymbols = 20;
constexpr size_t kMainSymbols = 299;
constexpr size_t kDistanceSymbols = 60;
constexpr size_t kLowDistanceSymbols = 17;
constexpr size_t kLengthCodeSymbols = 28;
constexpr size_t kAllSymbols =
    kMainSymbols + kDistanceSymbols + kLowDistanceSymbols + kLengthCodeSymbols;

// A symbol's smallest value and how many bits are added to it.
struct Base {
  uint32_t value = 0;
  uint32_t bits = 0;
};

// Each value begins where the one before it ends.
template <size_t kSize>
constexpr std::array<Base, kSize> Bases(std::array<uint8_t, kSize> bits) {
  std::array<Base, kSize> bases;
  uint32_t value = 0;
  for (size_t i = 0; i < kSize; ++i) {
    bases[i] = {.value = value, .bits = bits[i]};
    value += 1U << bits[i];
  }
  return bases;
}

constexpr auto kLengths = Bases(std::array<uint8_t, kLengthCodeSymbols>{
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2,
    2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5});
constexpr auto kDistances = Bases(std::array<uint8_t, kDistanceSymbols>{
    0,  0,  0,  0,  1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,
    6,  7,  7,  8,  8,  9,  9,  10, 10, 11, 11, 12, 12, 13, 13,
    14, 14, 15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18});
constexpr std::array<Base, 8> kShortDistances = {{{.value = 0, .bits = 2},
                                                  {.value = 4, .bits = 2},
                                                  {.value = 8, .bits = 3},
                                                  {.value = 16, .bits = 4},
                                                  {.value = 32, .bits = 5},
                                                  {.value = 64, .bits = 6},
                                                  {.value = 128, .bits = 6},
                                                  {.value = 192, .bits = 6}}};
static_assert(kDistances.back().value + (1U << 18) == kWindow);
static_assert(kLengths.back().value == 224);

absl::Status Damaged() {
  return absl::DataLossError("Not what RAR 3 or 4 packs");
}

// Bits of bytes that are in memory, as a filter's are.
class MemoryBits {
 public:
  explicit MemoryBits(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  // Zeros behind the end.
  uint32_t Take(uint32_t count) {
    uint32_t value = 0;
    for (; count > 0; --count, ++next_) {
      uint32_t bit = 0;
      if (next_ / 8 < bytes_.size()) {
        bit = uint32_t{bytes_[next_ / 8]} >> (7 - next_ % 8) & 1;
      }
      value = value << 1 | bit;
    }
    return value;
  }
  // A number that says how long it is.
  uint32_t Number() {
    switch (Take(2)) {
      case 0:
        return Take(4);
      case 1: {
        uint32_t high = Take(4);
        // A small negative one.
        if (high == 0) return 0xFFFF'FF00U | Take(8);
        return high << 4 | Take(4);
      }
      case 2:
        return Take(16);
      default:
        return Take(32);
    }
  }
  bool is_short() const { return next_ > 8 * bytes_.size(); }

 private:
  std::span<const uint8_t> bytes_;
  size_t next_ = 0;
};

}  // namespace

class Rar3Decoder::Input {
 public:
  explicit Input(ByteSource &source) : source_(source), buffer_(kBuffer) {}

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
    if (8 * missing_ > bit_count_) return End();
    return absl::OkStatus();
  }
  absl::StatusOr<uint32_t> Take(uint32_t count) {
    // It has its error from Skip().
    uint32_t value = 0;
    if (count > 16) {
      ASSIGN_OR_RETURN(value, Take(count - 16));
      count = 16;
    }
    value = value << count | Peek(count);
    RETURN_IF_ERROR(Skip(count));
    return value;
  }
  void SkipToByte() { bit_count_ -= bit_count_ % 8; }

  // As the SDK reads, which cannot hear of an error; status() has it.
  uint8_t Byte() {
    uint32_t value = Peek(8);
    bit_count_ -= 8;
    return static_cast<uint8_t>(value);
  }
  absl::Status status() const {
    if (8 * missing_ > bit_count_) return End();
    return absl::OkStatus();
  }

 private:
  static constexpr size_t kBuffer = size_t{64} << 10;

  absl::Status End() const {
    if (!status_.ok()) return status_;
    return absl::DataLossError("A file that RAR packed ends too early");
  }
  uint8_t NextByte() {
    if (next_ == end_ && status_.ok() && missing_ == 0) {
      absl::StatusOr<size_t> count = source_.Read(buffer_);
      status_ = count.status();
      next_ = 0;
      end_ = count.value_or(0);
    }
    if (next_ == end_) {
      ++missing_;
      return 0;
    }
    return buffer_[next_++];
  }

  ByteSource &source_;
  std::vector<uint8_t> buffer_;
  size_t next_ = 0;
  size_t end_ = 0;
  absl::Status status_;
  uint64_t bits_ = 0;
  uint64_t bit_count_ = 0;
  // How many bytes behind the end were taken for zeros.
  uint64_t missing_ = 0;
};

// The model of PPMd, which outlives a block and, in a solid archive, a file.
class Rar3Decoder::Ppmd {
 public:
  Ppmd() : reader_({.interface = {.Read = &ReadByte}, .input = nullptr}) {
    Ppmd7_Construct(&model_);
    model_.rc.dec.Stream = &reader_.interface;
  }
  ~Ppmd() { Ppmd7_Free(&model_, SdkAllocator()); }
  Ppmd(const Ppmd &) = delete;
  Ppmd &operator=(const Ppmd &) = delete;

  void Forget() {
    has_model_ = false;
    escape_ = 2;
  }

  // Reads the header of a block, behind its first bit.
  absl::Status Begin(Input &input) {
    ASSIGN_OR_RETURN(uint32_t flags, input.Take(7));
    if ((flags & 0x20) != 0) {
      ASSIGN_OR_RETURN(uint32_t mebibytes, input.Take(8));
      if ((flags & 0x40) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      uint32_t order = (flags & 0x1F) + 1;
      if (order > 16) order = 16 + (order - 16) * 3;
      if (order < PPMD7_MIN_ORDER) return Damaged();
      has_model_ = false;
      if (!Ppmd7_Alloc(&model_, (mebibytes + 1) << 20, SdkAllocator())) {
        return absl::ResourceExhaustedError("No memory for a PPMd model");
      }
      Ppmd7_Init(&model_, order);
      has_model_ = true;
    } else {
      if ((flags & 0x40) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      if (!has_model_) return Damaged();
    }
    reader_.input = &input;
    bool started = Ppmd7a_RangeDec_Init(&model_.rc.dec);
    RETURN_IF_ERROR(input.status());
    return started ? absl::OkStatus() : Damaged();
  }

  absl::StatusOr<uint8_t> Next(Input &input) {
    int symbol = Ppmd7a_DecodeSymbol(&model_);
    RETURN_IF_ERROR(input.status());
    if (symbol < 0) return Damaged();
    return static_cast<uint8_t>(symbol);
  }
  uint32_t escape() const { return escape_; }

 private:
  struct Reader {
    // First, so that the SDK's pointer to it is a pointer to the whole.
    IByteIn interface;
    Input *absl_nullable input;
  };
  static Byte ReadByte(IByteInPtr interface) {
    return reinterpret_cast<Reader *>(const_cast<IByteIn *>(interface))
        ->input->Byte();
  }

  Reader reader_;
  CPpmd7 model_;
  bool has_model_ = false;
  uint32_t escape_ = 2;
};

absl::Status Rar3Decoder::Code::Init(std::span<const uint8_t> lengths) {
  entries_.assign(size_t{1} << kLongestCode, Entry());
  size_t begin = 0;
  for (size_t length = 1; length <= kLongestCode; ++length) {
    size_t count = size_t{1} << (kLongestCode - length);
    for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
      if (lengths[symbol] != length) continue;
      if (count > entries_.size() - begin) return Damaged();
      std::ranges::fill(std::span(entries_).subspan(begin, count),
                        Entry{.symbol = static_cast<uint16_t>(symbol),
                              .length = static_cast<uint16_t>(length)});
      begin += count;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<size_t> Rar3Decoder::Code::Next(Input &input) const {
  Entry entry = entries_[input.Peek(kLongestCode)];
  if (entry.length == 0) return Damaged();
  RETURN_IF_ERROR(input.Skip(entry.length));
  return entry.symbol;
}

Rar3Decoder::Rar3Decoder()
    : ppmd_(std::make_unique<Ppmd>()), ring_(kRing), lengths_(kAllSymbols) {}

Rar3Decoder::~Rar3Decoder() = default;

void Rar3Decoder::Begin(ByteSource &packed, uint64_t size, bool solid) {
  // Where a block of PPMd did not end, its decoder has begun with the old
  // input, which goes now. One of LZ can go on: some files have no mark at
  // their end.
  bool is_within_ppmd = in_block_ && is_ppmd_;
  input_ = std::make_unique<Input>(packed);
  if (!solid) {
    solid_begin_ = unpacked_;
    status_ = absl::OkStatus();
    in_block_ = false;
    absl::c_fill(lengths_, uint8_t{0});
    distances_ = {};
    length_ = 0;
    programs_.clear();
    last_program_ = 0;
    ppmd_->Forget();
  } else if (!status_.ok() || is_within_ppmd) {
    status_ = absl::DataLossError(
        "It needs a file before it that could not be unpacked");
  }
  filters_.clear();
  file_begin_ = unpacked_;
  taken_ = unpacked_;
  size_ = size;
  read_ = 0;
  ended_ = false;
  ready_ = {};
}

absl::StatusOr<size_t> Rar3Decoder::Read(std::span<uint8_t> out) {
  RETURN_IF_ERROR(status_);
  if (out.empty()) return 0;
  if (read_ == size_) {
    // What is left can be of use to a solid file. Without it this one is whole.
    while (true) {
      absl::StatusOr<std::span<const uint8_t>> rest = Next();
      if (!rest.ok() || rest->empty()) break;
    }
    ended_ = true;
    return 0;
  }
  if (ready_.empty()) {
    absl::StatusOr<std::span<const uint8_t>> next = Next();
    if (next.ok() && next->empty()) {
      next = absl::DataLossError("A file is shorter than its header says");
    }
    if (!next.ok()) {
      status_ = next.status();
      return status_;
    }
    ready_ = *next;
  }
  size_t count = static_cast<size_t>(
      std::min<uint64_t>(std::min(out.size(), ready_.size()), size_ - read_));
  std::ranges::copy(ready_.first(count), out.begin());
  ready_ = ready_.subspan(count);
  read_ += count;
  return count;
}

absl::StatusOr<std::span<const uint8_t>> Rar3Decoder::Next() {
  while (true) {
    uint64_t end = unpacked_;
    if (!filters_.empty()) {
      const Filter &filter = filters_.front();
      if (filter.begin == taken_) {
        if (unpacked_ - taken_ >= filter.length) {
          RETURN_IF_ERROR(RunFilters());
          if (!filtered_.empty()) return filtered_;
          continue;
        }
        if (ended_) {
          return absl::DataLossError("A file ends within a filter's bytes");
        }
        RETURN_IF_ERROR(Unpack(taken_ + filter.length));
        continue;
      }
      end = std::min(end, filter.begin);
    }
    if (taken_ < end) {
      size_t begin = taken_ % kRing;
      size_t count =
          static_cast<size_t>(std::min<uint64_t>(end - taken_, kRing - begin));
      taken_ += count;
      return std::span<const uint8_t>(ring_).subspan(begin, count);
    }
    if (ended_) return std::span<const uint8_t>();
    RETURN_IF_ERROR(Unpack(unpacked_ + kStep));
  }
}

absl::Status Rar3Decoder::Unpack(uint64_t goal) {
  size_t filters = filters_.size();
  while (unpacked_ < goal && !ended_ && filters_.size() == filters) {
    if (!in_block_) {
      RETURN_IF_ERROR(ReadBlockHeader());
    }
    RETURN_IF_ERROR(is_ppmd_ ? UnpackPpmd(goal) : UnpackLz(goal));
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::ReadBlockHeader() {
  input_->SkipToByte();
  ASSIGN_OR_RETURN(uint32_t is_ppmd, input_->Take(1));
  is_ppmd_ = is_ppmd != 0;
  RETURN_IF_ERROR(is_ppmd_ ? ppmd_->Begin(*input_) : ReadCodes());
  in_block_ = true;
  return absl::OkStatus();
}

absl::Status Rar3Decoder::ReadCodes() {
  // Neither outlives the block. libarchive keeps them.
  low_distance_ = 0;
  low_distance_repeats_ = 0;
  ASSIGN_OR_RETURN(uint32_t keep, input_->Take(1));
  if (keep == 0) absl::c_fill(lengths_, uint8_t{0});

  std::array<uint8_t, kLengthSymbols> code_lengths = {};
  for (size_t i = 0; i < code_lengths.size(); ++i) {
    ASSIGN_OR_RETURN(uint32_t length, input_->Take(4));
    if (length == 0xF) {
      ASSIGN_OR_RETURN(uint32_t zeros, input_->Take(4));
      if (zeros > 0) {
        // They are zeros already, and this is one of them.
        i += zeros + 1;
        continue;
      }
    }
    code_lengths[i] = static_cast<uint8_t>(length);
  }
  Code code;
  RETURN_IF_ERROR(code.Init(code_lengths));
  for (size_t i = 0; i < lengths_.size();) {
    ASSIGN_OR_RETURN(size_t symbol, code.Next(*input_));
    if (symbol < 16) {
      lengths_[i] = (lengths_[i] + symbol) & 0xF;
      ++i;
      continue;
    }
    // Two repeat the last length and two are for zeros, one of each for few.
    bool few = symbol % 2 == 0;
    ASSIGN_OR_RETURN(uint32_t count, input_->Take(few ? 3 : 7));
    count += few ? 3 : 11;
    if (symbol < 18 && i == 0) return Damaged();
    uint8_t length = symbol < 18 ? lengths_[i - 1] : uint8_t{0};
    for (; count > 0 && i < lengths_.size(); --count) lengths_[i++] = length;
  }

  std::span<const uint8_t> rest = lengths_;
  auto take = [&rest](size_t count) {
    std::span<const uint8_t> front = rest.first(count);
    rest = rest.subspan(count);
    return front;
  };
  RETURN_IF_ERROR(main_code_.Init(take(kMainSymbols)));
  RETURN_IF_ERROR(distance_code_.Init(take(kDistanceSymbols)));
  RETURN_IF_ERROR(low_distance_code_.Init(take(kLowDistanceSymbols)));
  return length_code_.Init(take(kLengthCodeSymbols));
}

absl::StatusOr<uint32_t> Rar3Decoder::LowDistance() {
  if (low_distance_repeats_ > 0) {
    --low_distance_repeats_;
    return low_distance_;
  }
  ASSIGN_OR_RETURN(size_t symbol, low_distance_code_.Next(*input_));
  if (symbol == 16) {
    low_distance_repeats_ = 15;
  } else {
    low_distance_ = static_cast<uint32_t>(symbol);
  }
  return low_distance_;
}

absl::StatusOr<uint32_t> Rar3Decoder::Length(size_t symbol) {
  ASSIGN_OR_RETURN(uint32_t more, input_->Take(kLengths[symbol].bits));
  return kLengths[symbol].value + more;
}

absl::Status Rar3Decoder::UnpackLz(uint64_t goal) {
  while (unpacked_ < goal) {
    ASSIGN_OR_RETURN(size_t symbol, main_code_.Next(*input_));
    if (symbol < 256) {
      Put(static_cast<uint8_t>(symbol));
      continue;
    }
    if (symbol == 256) {
      ASSIGN_OR_RETURN(uint32_t goes_on, input_->Take(1));
      if (goes_on != 0) {
        in_block_ = false;
        return absl::OkStatus();
      }
      ASSIGN_OR_RETURN(uint32_t new_block, input_->Take(1));
      // Without one, the next solid file uses these codes.
      in_block_ = new_block == 0;
      ended_ = true;
      return absl::OkStatus();
    }
    if (symbol == 257) {
      ASSIGN_OR_RETURN(uint32_t flags, input_->Take(8));
      uint32_t size = (flags & 7) + 1;
      if (size == 7) {
        ASSIGN_OR_RETURN(uint32_t more, input_->Take(8));
        size += more;
      } else if (size == 8) {
        ASSIGN_OR_RETURN(size, input_->Take(16));
      }
      std::vector<uint8_t> bytes(size);
      for (uint8_t &byte : bytes) {
        ASSIGN_OR_RETURN(uint32_t value, input_->Take(8));
        byte = static_cast<uint8_t>(value);
      }
      return AddFilter(static_cast<uint8_t>(flags), bytes);
    }
    if (symbol == 258) {
      // The last one again.
      if (length_ > 0) Copy(distances_[0], length_);
      continue;
    }
    // Moves the distances before this one up, and it to the front.
    auto remember = [this](size_t place, uint32_t distance) {
      for (; place > 0; --place) distances_[place] = distances_[place - 1];
      distances_[0] = distance;
    };
    if (symbol < 263) {
      size_t place = symbol - 259;
      remember(place, distances_[place]);
      ASSIGN_OR_RETURN(size_t length_symbol, length_code_.Next(*input_));
      ASSIGN_OR_RETURN(length_, Length(length_symbol));
      length_ += 2;
    } else if (symbol < 271) {
      const Base &base = kShortDistances[symbol - 263];
      ASSIGN_OR_RETURN(uint32_t more, input_->Take(base.bits));
      remember(3, base.value + more + 1);
      length_ = 2;
    } else {
      ASSIGN_OR_RETURN(length_, Length(symbol - 271));
      length_ += 3;
      ASSIGN_OR_RETURN(size_t distance_symbol, distance_code_.Next(*input_));
      const Base &base = kDistances[distance_symbol];
      uint32_t distance = base.value + 1;
      if (base.bits < 4) {
        ASSIGN_OR_RETURN(uint32_t more, input_->Take(base.bits));
        distance += more;
      } else {
        ASSIGN_OR_RETURN(uint32_t high, input_->Take(base.bits - 4));
        ASSIGN_OR_RETURN(uint32_t low, LowDistance());
        distance += high << 4 | low;
      }
      if (distance >= 0x2000) ++length_;
      if (distance >= 0x40000) ++length_;
      remember(3, distance);
    }
    Copy(distances_[0], length_);
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::UnpackPpmd(uint64_t goal) {
  while (unpacked_ < goal) {
    ASSIGN_OR_RETURN(uint8_t byte, ppmd_->Next(*input_));
    if (byte != ppmd_->escape()) {
      Put(byte);
      continue;
    }
    ASSIGN_OR_RETURN(uint8_t code, ppmd_->Next(*input_));
    switch (code) {
      case 0:
        in_block_ = false;
        return absl::OkStatus();
      case 2:
        in_block_ = false;
        ended_ = true;
        return absl::OkStatus();
      case 3: {
        ASSIGN_OR_RETURN(uint8_t flags, ppmd_->Next(*input_));
        size_t size = (flags & 7) + size_t{1};
        if (size == 7) {
          ASSIGN_OR_RETURN(uint8_t more, ppmd_->Next(*input_));
          size += more;
        } else if (size == 8) {
          ASSIGN_OR_RETURN(uint8_t high, ppmd_->Next(*input_));
          ASSIGN_OR_RETURN(uint8_t low, ppmd_->Next(*input_));
          size = size_t{high} << 8 | low;
        }
        std::vector<uint8_t> bytes(size);
        for (uint8_t &value : bytes) {
          ASSIGN_OR_RETURN(value, ppmd_->Next(*input_));
        }
        return AddFilter(flags, bytes);
      }
      case 4: {
        uint64_t distance = 0;
        for (int i = 0; i < 3; ++i) {
          ASSIGN_OR_RETURN(uint8_t part, ppmd_->Next(*input_));
          distance = distance << 8 | part;
        }
        ASSIGN_OR_RETURN(uint8_t length, ppmd_->Next(*input_));
        Copy(distance + 2, uint64_t{length} + 32);
        break;
      }
      case 5: {
        ASSIGN_OR_RETURN(uint8_t length, ppmd_->Next(*input_));
        Copy(1, uint64_t{length} + 4);
        break;
      }
      default:
        // The byte itself, which is written with any other behind it.
        Put(byte);
        break;
    }
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::AddFilter(uint8_t flags,
                                    std::span<const uint8_t> bytes) {
  // Any more would not be of use to a file, but take memory.
  constexpr size_t kMostPrograms = 1024;
  constexpr size_t kMostFilters = 8192;
  // Each takes time for the same bytes. One is usual.
  constexpr size_t kMostTogether = 32;
  // RAR runs a filter in so much memory. Those that do not change the bytes in
  // place have room for half as many.
  constexpr uint64_t kFilterMemory = uint64_t{256} << 10;
  MemoryBits bits(bytes);
  if ((flags & 0x80) != 0) {
    uint32_t number = bits.Number();
    if (number == 0) {
      programs_.clear();
    } else {
      --number;
    }
    last_program_ = number;
  }
  if (last_program_ > programs_.size() || last_program_ == kMostPrograms ||
      filters_.size() == kMostFilters) {
    return Damaged();
  }
  bool is_new = last_program_ == programs_.size();
  Filter filter;
  filter.begin = unpacked_ + bits.Number();
  if ((flags & 0x40) != 0) filter.begin += 258;
  uint32_t length = is_new ? 0 : programs_[last_program_].last_length;
  if ((flags & 0x20) != 0) length = bits.Number();
  filter.length = length;
  if ((flags & 0x10) != 0) {
    uint32_t mask = bits.Take(7);
    for (size_t i = 0; i < filter.registers.size(); ++i) {
      if ((mask >> i & 1) != 0) filter.registers[i] = bits.Number();
    }
  }
  if (is_new) {
    // The checksum and size of each program that RAR has.
    struct Known {
      uint32_t crc32;
      size_t size;
      FilterKind kind;
    };
    constexpr std::array<Known, 6> kKnown = {
        {{.crc32 = 0xAD576887, .size = 53, .kind = FilterKind::kE8},
         {.crc32 = 0x3CD7E57E, .size = 57, .kind = FilterKind::kE8E9},
         {.crc32 = 0x3769893F, .size = 120, .kind = FilterKind::kItanium},
         {.crc32 = 0x0E06077D, .size = 29, .kind = FilterKind::kDelta},
         {.crc32 = 0x1C2C5DC8, .size = 149, .kind = FilterKind::kRgb},
         {.crc32 = 0xBC85E701, .size = 216, .kind = FilterKind::kAudio}}};
    uint32_t size = bits.Number();
    if (size > bytes.size()) return Damaged();
    std::vector<uint8_t> program(size);
    for (uint8_t &byte : program) byte = static_cast<uint8_t>(bits.Take(8));
    if (bits.is_short()) return Damaged();
    Crc32 crc32;
    crc32.Update(program);
    const auto *known = absl::c_find_if(kKnown, [&](const Known &one) {
      return one.crc32 == crc32.value() && one.size == size;
    });
    if (known == kKnown.end()) {
      return absl::UnimplementedError("A filter that is not one of RAR's own");
    }
    programs_.push_back({.kind = known->kind});
  }
  if (bits.is_short()) return Damaged();
  FilterProgram &program = programs_[last_program_];
  program.last_length = length;
  filter.kind = program.kind;
  bool in_place = filter.kind == FilterKind::kE8 ||
                  filter.kind == FilterKind::kE8E9 ||
                  filter.kind == FilterKind::kItanium;
  if (filter.length > (in_place ? kFilterMemory : kFilterMemory / 2)) {
    return Damaged();
  }
  if (filters_.size() >= kMostTogether &&
      filters_[filters_.size() - kMostTogether].begin == filter.begin) {
    return Damaged();
  }
  // It must not be for bytes before those of the last one.
  if (!filters_.empty() && filter.begin < filters_.back().begin) {
    return Damaged();
  }
  if (filter.kind == FilterKind::kRgb && filter.registers[0] < 3) {
    return Damaged();
  }
  filters_.push_back(filter);
  return absl::OkStatus();
}

absl::Status Rar3Decoder::RunFilters() {
  uint64_t begin = taken_;
  uint64_t length = filters_.front().length;
  filtered_.resize(length);
  for (uint64_t i = 0; i < length; ++i) {
    filtered_[i] = ring_[(begin + i) % kRing];
  }
  taken_ += length;
  auto offset = static_cast<uint32_t>(begin - file_begin_);
  while (!filters_.empty() && filters_.front().begin == begin) {
    Filter filter = filters_.front();
    filters_.pop_front();
    if (filter.length != length) return Damaged();
    switch (filter.kind) {
      case FilterKind::kE8:
        UndoRarE8(filtered_, /*jumps=*/false, offset);
        break;
      case FilterKind::kE8E9:
        UndoRarE8(filtered_, /*jumps=*/true, offset);
        break;
      case FilterKind::kItanium:
        UndoRarItanium(filtered_, offset);
        break;
      case FilterKind::kDelta:
        filtered_ = UndoRarDelta(filtered_, filter.registers[0]);
        break;
      case FilterKind::kRgb:
        filtered_ =
            UndoRarRgb(filtered_, filter.registers[0], filter.registers[1]);
        break;
      case FilterKind::kAudio:
        filtered_ = UndoRarAudio(filtered_, filter.registers[0]);
        break;
    }
    // A filter of nothing says nothing of the next one.
    if (length == 0) break;
  }
  if (!filters_.empty() && filters_.front().begin < taken_) return Damaged();
  return absl::OkStatus();
}

void Rar3Decoder::Put(uint8_t byte) {
  ring_[unpacked_ % kRing] = byte;
  ++unpacked_;
}

void Rar3Decoder::Copy(uint64_t distance, uint64_t length) {
  for (; length > 0; --length) {
    // RAR's own takes zeros for what is before the first file.
    bool is_there = distance <= unpacked_ - solid_begin_ && distance <= kRing;
    Put(is_there ? ring_[(unpacked_ - distance) % kRing] : uint8_t{0});
  }
}

}  // namespace refold
