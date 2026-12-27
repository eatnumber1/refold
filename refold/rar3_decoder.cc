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
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/byte_source.h"
#include "refold/rar3_filter_calls.h"
#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"
#include "refold/sdk.h"

namespace refold {
namespace {

constexpr uint64_t kWindow = kRar3Window;
constexpr uint64_t kRing = 2 * kWindow;
// How much is unpacked before some is handed out.
constexpr uint64_t kStep = uint64_t{64} << 10;

absl::Status Damaged() {
  return absl::DataLossError("Not what RAR 3 or 4 packs");
}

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
  // Returns the bits that it skips.
  Rar3Bits SkipToByte() {
    auto count = static_cast<uint32_t>(bit_count_ % 8);
    uint32_t value = Peek(count);
    bit_count_ -= count;
    return {.value = value, .count = count};
  }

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
  absl::Status Begin(Input &input, Rar3PpmdHeader &header) {
    ASSIGN_OR_RETURN(uint32_t flags, input.Take(7));
    header.flags = flags;
    if ((flags & kRar3PpmdNewModel) != 0) {
      ASSIGN_OR_RETURN(uint32_t mebibytes, input.Take(8));
      header.mebibytes = mebibytes;
      if ((flags & kRar3PpmdNewEscape) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      uint32_t order = Rar3PpmdOrderOf(flags);
      if (order < PPMD7_MIN_ORDER) return Damaged();
      has_model_ = false;
      if (!Ppmd7_Alloc(&model_, (mebibytes + 1) << 20, SdkAllocator())) {
        return absl::ResourceExhaustedError("No memory for a PPMd model");
      }
      Ppmd7_Init(&model_, order);
      has_model_ = true;
    } else {
      if ((flags & kRar3PpmdNewEscape) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      if (!has_model_) return Damaged();
    }
    header.escape = static_cast<uint8_t>(escape_);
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
  entries_.assign(size_t{1} << kRar3LongestCode, Entry());
  size_t begin = 0;
  for (size_t length = 1; length <= kRar3LongestCode; ++length) {
    size_t count = size_t{1} << (kRar3LongestCode - length);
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
  Entry entry = entries_[input.Peek(kRar3LongestCode)];
  if (entry.length == 0) return Damaged();
  RETURN_IF_ERROR(input.Skip(entry.length));
  return entry.symbol;
}

Rar3Decoder::Rar3Decoder() : ppmd_(std::make_unique<Ppmd>()), ring_(kRing) {}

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
    filter_calls_.Forget();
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
      const Rar3FilterUse &filter = filters_.front();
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
  uint32_t padding = input_->SkipToByte().value;
  ASSIGN_OR_RETURN(uint32_t is_ppmd, input_->Take(1));
  is_ppmd_ = is_ppmd != 0;
  if (is_ppmd_) {
    Rar3PpmdHeader header = {.padding = padding};
    RETURN_IF_ERROR(ppmd_->Begin(*input_, header));
    if (listener_ != nullptr) listener_->OnPpmdBlock(header);
  } else {
    Rar3LzHeader header = {.padding = padding, .spelling = {}};
    RETURN_IF_ERROR(ReadCodes(header));
    if (listener_ != nullptr) {
      header.lengths = lengths_;
      listener_->OnLzBlock(header);
    }
  }
  in_block_ = true;
  return absl::OkStatus();
}

absl::Status Rar3Decoder::ReadCodes(Rar3LzHeader &header) {
  auto spell = [&](uint32_t value, uint32_t count) {
    if (listener_ != nullptr) {
      header.spelling.push_back({.value = value, .count = count});
    }
  };
  // Neither outlives the block. libarchive keeps them.
  low_distance_ = 0;
  low_distance_repeats_ = 0;
  ASSIGN_OR_RETURN(uint32_t keep, input_->Take(1));
  spell(keep, 1);
  if (keep == 0) absl::c_fill(lengths_, uint8_t{0});

  std::array<uint8_t, kRar3CodeLengthSymbols> code_lengths = {};
  for (size_t i = 0; i < code_lengths.size(); ++i) {
    ASSIGN_OR_RETURN(uint32_t length, input_->Take(4));
    spell(length, 4);
    if (length == 0xF) {
      ASSIGN_OR_RETURN(uint32_t zeros, input_->Take(4));
      spell(zeros, 4);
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
    uint32_t ahead = input_->Peek(kRar3LongestCode);
    ASSIGN_OR_RETURN(size_t symbol, code.Next(*input_));
    uint32_t bits = code_lengths[symbol];
    spell(ahead >> (kRar3LongestCode - bits), bits);
    if (symbol < 16) {
      lengths_[i] = (lengths_[i] + symbol) & 0xF;
      ++i;
      continue;
    }
    // Two repeat the last length and two are for zeros, one of each for few.
    bool few = symbol % 2 == 0;
    ASSIGN_OR_RETURN(uint32_t count, input_->Take(few ? 3 : 7));
    spell(count, few ? 3 : 7);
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
  RETURN_IF_ERROR(main_code_.Init(take(kRar3MainSymbols)));
  RETURN_IF_ERROR(distance_code_.Init(take(kRar3DistanceSymbols)));
  RETURN_IF_ERROR(low_distance_code_.Init(take(kRar3LowDistanceSymbols)));
  return length_code_.Init(take(kRar3LengthSymbols));
}

absl::StatusOr<uint32_t> Rar3Decoder::LowDistance(bool &said_same) {
  if (low_distance_repeats_ > 0) {
    --low_distance_repeats_;
    return low_distance_;
  }
  ASSIGN_OR_RETURN(size_t symbol, low_distance_code_.Next(*input_));
  if (symbol == kRar3SameLowSymbol) {
    said_same = true;
    low_distance_repeats_ = kRar3SameLowRepeats;
  } else {
    low_distance_ = static_cast<uint32_t>(symbol);
  }
  return low_distance_;
}

absl::StatusOr<uint32_t> Rar3Decoder::Length(size_t symbol) {
  ASSIGN_OR_RETURN(uint32_t more, input_->Take(kRar3LengthBases[symbol].bits));
  return kRar3LengthBases[symbol].value + more;
}

absl::Status Rar3Decoder::UnpackLz(uint64_t goal) {
  while (unpacked_ < goal) {
    ASSIGN_OR_RETURN(size_t symbol, main_code_.Next(*input_));
    if (symbol < 256) {
      auto byte = static_cast<uint8_t>(symbol);
      Tell({.kind = Rar3Step::Kind::kLiteral, .value = byte, .length = 1});
      Put(byte);
      continue;
    }
    if (symbol == kRar3EndSymbol) {
      ASSIGN_OR_RETURN(uint32_t goes_on, input_->Take(1));
      if (goes_on != 0) {
        Tell({.kind = Rar3Step::Kind::kLzEnd, .value = 1});
        in_block_ = false;
        return absl::OkStatus();
      }
      ASSIGN_OR_RETURN(uint32_t new_block, input_->Take(1));
      Tell({.kind = Rar3Step::Kind::kLzEnd,
            .value = static_cast<uint8_t>(2 * new_block)});
      // Without one, the next solid file uses these codes.
      in_block_ = new_block == 0;
      ended_ = true;
      return absl::OkStatus();
    }
    if (symbol == kRar3FilterSymbol) {
      return ReadFilter([this] { return input_->Take(8); });
    }
    if (symbol == kRar3RepeatSymbol) {
      Tell({.kind = Rar3Step::Kind::kRepeat,
            .length = length_,
            .distance = distances_[0]});
      if (length_ > 0) Copy(distances_[0], length_);
      continue;
    }
    // Moves the distances before this one up, and it to the front.
    auto remember = [this](size_t place, uint32_t distance) {
      for (; place > 0; --place) distances_[place] = distances_[place - 1];
      distances_[0] = distance;
    };
    Rar3Step step;
    if (symbol < kRar3ShortSymbol) {
      size_t place = symbol - kRar3OldDistanceSymbol;
      step.kind = Rar3Step::Kind::kOldDistance;
      step.value = static_cast<uint8_t>(place);
      remember(place, distances_[place]);
      ASSIGN_OR_RETURN(size_t length_symbol, length_code_.Next(*input_));
      ASSIGN_OR_RETURN(length_, Length(length_symbol));
      length_ += kRar3OldLength;
    } else if (symbol < kRar3MatchSymbol) {
      step.kind = Rar3Step::Kind::kShort;
      const Rar3Base &base = kRar3ShortBases[symbol - kRar3ShortSymbol];
      ASSIGN_OR_RETURN(uint32_t more, input_->Take(base.bits));
      remember(3, base.value + more + 1);
      length_ = kRar3ShortLength;
    } else {
      step.kind = Rar3Step::Kind::kMatch;
      ASSIGN_OR_RETURN(length_, Length(symbol - kRar3MatchSymbol));
      ASSIGN_OR_RETURN(size_t distance_symbol, distance_code_.Next(*input_));
      const Rar3Base &base = kRar3DistanceBases[distance_symbol];
      uint32_t distance = base.value + 1;
      if (base.bits < kRar3LowBits) {
        ASSIGN_OR_RETURN(uint32_t more, input_->Take(base.bits));
        distance += more;
      } else {
        ASSIGN_OR_RETURN(uint32_t high, input_->Take(base.bits - kRar3LowBits));
        ASSIGN_OR_RETURN(uint32_t low, LowDistance(step.same_low));
        distance += high << kRar3LowBits | low;
      }
      length_ += kRar3MatchLength + Rar3FarLength(distance);
      remember(3, distance);
    }
    step.length = length_;
    step.distance = distances_[0];
    Tell(step);
    Copy(distances_[0], length_);
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::UnpackPpmd(uint64_t goal) {
  while (unpacked_ < goal) {
    ASSIGN_OR_RETURN(uint8_t byte, ppmd_->Next(*input_));
    if (byte != ppmd_->escape()) {
      Tell({.kind = Rar3Step::Kind::kPpmdLiteral, .value = byte, .length = 1});
      Put(byte);
      continue;
    }
    ASSIGN_OR_RETURN(uint8_t code, ppmd_->Next(*input_));
    switch (code) {
      case kRar3PpmdNewBlock:
      case kRar3PpmdEndOfFile:
        Tell({.kind = Rar3Step::Kind::kPpmdEnd, .value = code});
        in_block_ = false;
        ended_ = code == kRar3PpmdEndOfFile;
        return absl::OkStatus();
      case kRar3PpmdFilter:
        return ReadFilter([this]() -> absl::StatusOr<uint32_t> {
          ASSIGN_OR_RETURN(uint8_t next, ppmd_->Next(*input_));
          return next;
        });
      case kRar3PpmdCopy: {
        uint32_t distance = 0;
        for (int i = 0; i < 3; ++i) {
          ASSIGN_OR_RETURN(uint8_t part, ppmd_->Next(*input_));
          distance = distance << 8 | part;
        }
        distance += kRar3PpmdCopyDistance;
        ASSIGN_OR_RETURN(uint32_t length, ppmd_->Next(*input_));
        length += kRar3PpmdCopyLength;
        Tell({.kind = Rar3Step::Kind::kPpmdCopy,
              .length = length,
              .distance = distance});
        Copy(distance, length);
        break;
      }
      case kRar3PpmdRun: {
        ASSIGN_OR_RETURN(uint32_t length, ppmd_->Next(*input_));
        length += kRar3PpmdRunLength;
        Tell({.kind = Rar3Step::Kind::kPpmdRun,
              .length = length,
              .distance = 1});
        Copy(1, length);
        break;
      }
      default:
        // The byte itself, which is written with any other behind it.
        Tell(
            {.kind = Rar3Step::Kind::kPpmdLiteral, .value = byte, .length = 1});
        Put(byte);
        break;
    }
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::ReadFilter(
    absl::FunctionRef<absl::StatusOr<uint32_t>()> next) {
  std::vector<uint8_t> call;
  auto take = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(uint32_t byte, next());
    call.push_back(static_cast<uint8_t>(byte));
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(take());
  while (call.size() < Rar3FilterCallHead(call[0])) RETURN_IF_ERROR(take());
  size_t size = Rar3FilterCallSize(call);
  while (call.size() < size) RETURN_IF_ERROR(take());
  if (listener_ != nullptr) listener_->OnFilter(call);
  return AddFilter(call);
}

absl::Status Rar3Decoder::AddFilter(std::span<const uint8_t> call) {
  // Any more would not be of use to a file, but take memory.
  constexpr size_t kMostFilters = 8192;
  // Each takes time for the same bytes. One is usual.
  constexpr size_t kMostTogether = 32;
  if (filters_.size() == kMostFilters) return Damaged();
  ASSIGN_OR_RETURN(Rar3FilterUse filter, filter_calls_.Read(call, unpacked_));
  if (filters_.size() >= kMostTogether &&
      filters_[filters_.size() - kMostTogether].begin == filter.begin) {
    return Damaged();
  }
  // It must not be for bytes before those of the last one.
  if (!filters_.empty() && filter.begin < filters_.back().begin) {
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
    Rar3FilterUse filter = filters_.front();
    filters_.pop_front();
    if (filter.length != length) return Damaged();
    UndoRarFilter(filter, offset, filtered_);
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
