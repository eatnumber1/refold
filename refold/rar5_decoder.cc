// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar5_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/encoding.h"
#include "refold/rar3_filter_steps.h"
#include "refold/rar3_filters.h"
#include "refold/rar_bits.h"
#include "refold/window_reads.h"

namespace refold {
namespace {

void UndoCalls(std::span<uint8_t> data, bool jumps, uint32_t offset) {
  size_t i = 0;
  while (data.size() - i >= 5) {
    uint8_t opcode = data[i++];
    if (opcode != 0xE8 && !(jumps && opcode == 0xE9)) continue;
    // It is the program's size too: RAR 3 counts on.
    uint32_t place = (offset + static_cast<uint32_t>(i)) % kRar3ProgramSize;
    std::span<uint8_t, 4> field = data.subspan(i).first<4>();
    StoreRar3Field(field, UndoRar3Call(LoadRar3Field(field), place));
    i += 4;
  }
}

void UndoArm(std::span<uint8_t> data, uint32_t offset) {
  for (size_t i = 0; data.size() - i >= 4; i += 4) {
    std::span<uint8_t, 4> field = data.subspan(i).first<4>();
    // A call that is always made.
    if (field[3] != 0xEB) continue;
    constexpr uint32_t kPlace = 0xFF'FFFF;
    uint32_t number = LoadRar3Field(field);
    uint32_t distance = number - (offset + static_cast<uint32_t>(i)) / 4;
    StoreRar3Field(field, (number & ~kPlace) | (distance & kPlace));
  }
}

}  // namespace

double Rar5Decoder::Seconds(uint64_t packed, uint64_t unpacked) const {
  return Rar5Seconds(packed, unpacked);
}

absl::Status Rar5Decoder::BeginFile() {
  // Each file begins with a block of its own.
  in_block_ = false;
  return absl::OkStatus();
}

void Rar5Decoder::Forget() {
  has_codes_ = false;
  distances_ = {};
  length_ = 0;
}

absl::Status Rar5Decoder::Unpack(uint64_t goal) {
  size_t filters = filters_.size();
  while (unpacked() < goal && !ended() && filters_.size() == filters) {
    if (!in_block_) RETURN_IF_ERROR(ReadBlockHeader());
    RETURN_IF_ERROR(UnpackBlock(goal));
    // A symbol went on behind it.
    if (in_block_ && left() + int64_t{padding_} < 0) return NotPackedByRar();
  }
  return absl::OkStatus();
}

absl::Status Rar5Decoder::ReadBlockHeader() {
  ASSIGN_OR_RETURN(uint32_t flags, input().Take(8));
  ASSIGN_OR_RETURN(uint32_t check, input().Take(8));
  uint32_t size_bytes = (flags >> 3 & 3) + 1;
  if (size_bytes > 3) return NotPackedByRar();
  uint32_t size = 0;
  check ^= flags ^ 0x5A;
  for (uint32_t i = 0; i < size_bytes; ++i) {
    ASSIGN_OR_RETURN(uint32_t byte, input().Take(8));
    size |= byte << (8 * i);
    check ^= byte;
  }
  if (check != 0) return NotPackedByRar();
  is_last_block_ = (flags & 0x40) != 0;
  // Of the last byte only some bits count.
  padding_ = size == 0 ? 0 : 7 - (flags & 7);
  block_end_ = input().position() + 8 * uint64_t{size} - padding_;
  if ((flags & 0x80) != 0) {
    RETURN_IF_ERROR(ReadCodes());
  } else if (!has_codes_) {
    return NotPackedByRar();
  }
  in_block_ = true;
  return absl::OkStatus();
}

absl::Status Rar5Decoder::ReadCodes() {
  // Not until it has all of them.
  has_codes_ = false;
  std::array<uint8_t, kRar5CodeLengthSymbols> code_lengths = {};
  for (size_t i = 0; i < code_lengths.size(); ++i) {
    ASSIGN_OR_RETURN(uint32_t length, input().Take(4));
    if (length == 0xF) {
      ASSIGN_OR_RETURN(uint32_t zeros, input().Take(4));
      if (zeros > 0) {
        // They are zeros already, and this is one of them.
        i += zeros + 1;
        continue;
      }
    }
    code_lengths[i] = static_cast<uint8_t>(length);
  }
  RarPrefixCode code;
  RETURN_IF_ERROR(code.Init(code_lengths));
  for (size_t i = 0; i < lengths_.size();) {
    ASSIGN_OR_RETURN(size_t symbol, code.Next(input()));
    if (symbol < 16) {
      lengths_[i++] = static_cast<uint8_t>(symbol);
      continue;
    }
    // Two repeat the last length and two are for zeros, one of each for few.
    bool few = symbol % 2 == 0;
    ASSIGN_OR_RETURN(uint32_t count, input().Take(few ? 3 : 7));
    count += few ? 3 : 11;
    if (symbol < 18 && i == 0) return NotPackedByRar();
    uint8_t length = symbol < 18 ? lengths_[i - 1] : uint8_t{0};
    for (; count > 0 && i < lengths_.size(); --count) lengths_[i++] = length;
  }
  RETURN_IF_ERROR(InitCodes());
  has_codes_ = true;
  return absl::OkStatus();
}

absl::Status Rar5Decoder::InitCodes() {
  std::span<const uint8_t> rest = lengths_;
  auto take = [&rest](size_t count) {
    std::span<const uint8_t> front = rest.first(count);
    rest = rest.subspan(count);
    return front;
  };
  RETURN_IF_ERROR(main_code_.Init(take(kRar5MainSymbols)));
  RETURN_IF_ERROR(distance_code_.Init(take(kRar5DistanceSymbols)));
  RETURN_IF_ERROR(low_distance_code_.Init(take(kRar5LowDistanceSymbols)));
  return length_code_.Init(take(kRar5LengthSymbols));
}

absl::Status Rar5Decoder::EndBlock() {
  int64_t skipped = left() + int64_t{padding_};
  if (skipped < 0) return NotPackedByRar();
  RETURN_IF_ERROR(input().Skip(static_cast<uint32_t>(skipped)));
  in_block_ = false;
  set_ended(is_last_block_);
  return absl::OkStatus();
}

absl::StatusOr<uint32_t> Rar5Decoder::Length(size_t symbol) {
  auto slot = static_cast<uint32_t>(symbol);
  if (slot < 8) return 2 + slot;
  uint32_t bits = slot / 4 - 1;
  ASSIGN_OR_RETURN(uint32_t more, input().Take(bits));
  return 2 + ((4 | slot % 4) << bits) + more;
}

absl::StatusOr<uint64_t> Rar5Decoder::Distance() {
  ASSIGN_OR_RETURN(size_t symbol, distance_code_.Next(input()));
  if (symbol < 4) return 1 + symbol;
  auto bits = static_cast<uint32_t>(symbol / 2 - 1);
  uint64_t distance = 1 + (uint64_t{2 | symbol % 2} << bits);
  // The low bits of a long one have a code of their own.
  constexpr uint32_t kLowBits = 4;
  if (bits < kLowBits) {
    ASSIGN_OR_RETURN(uint32_t more, input().Take(bits));
    return distance + more;
  }
  ASSIGN_OR_RETURN(uint32_t high, input().Take(bits - kLowBits));
  ASSIGN_OR_RETURN(size_t low, low_distance_code_.Next(input()));
  return distance + (uint64_t{high} << kLowBits) + low;
}

absl::Status Rar5Decoder::UnpackBlock(uint64_t goal) {
  while (unpacked() < goal) {
    if (left() <= 0) return EndBlock();
    ASSIGN_OR_RETURN(size_t symbol, main_code_.Next(input()));
    if (symbol < 256) {
      Put(static_cast<uint8_t>(symbol));
      continue;
    }
    if (symbol == kRar5FilterSymbol) return ReadFilter();
    if (symbol >= kRar5MatchSymbol) {
      ASSIGN_OR_RETURN(length_, Length(symbol - kRar5MatchSymbol));
      ASSIGN_OR_RETURN(uint64_t distance, Distance());
      // RAR writes none that is too short to be worth it so far away.
      for (uint64_t far : {0x100U, 0x2000U, 0x40000U}) {
        if (distance > far) ++length_;
      }
      std::shift_right(distances_.begin(), distances_.end(), 1);
      distances_[0] = distance;
    } else if (symbol >= kRar5OldDistanceSymbol) {
      // It becomes the first, and those before it move up.
      for (size_t i = symbol - kRar5OldDistanceSymbol; i > 0; --i) {
        std::swap(distances_.at(i), distances_.at(i - 1));
      }
      ASSIGN_OR_RETURN(size_t length_symbol, length_code_.Next(input()));
      ASSIGN_OR_RETURN(length_, Length(length_symbol));
    }
    // Else it is the last one again.
    if (length_ > 0) Copy(distances_[0], length_);
  }
  return absl::OkStatus();
}

absl::StatusOr<uint32_t> Rar5Decoder::FilterNumber() {
  ASSIGN_OR_RETURN(uint32_t more_bytes, input().Take(2));
  uint32_t number = 0;
  for (uint32_t i = 0; i <= more_bytes; ++i) {
    ASSIGN_OR_RETURN(uint32_t byte, input().Take(8));
    number |= byte << (8 * i);
  }
  return number;
}

bool Rar5Decoder::IsRight(const FilterUse &filter) {
  return filter.length > 0 && filter.length <= kLongestRar5Filter &&
         filter.kind <= Rar5FilterKind::kArm &&
         (filter.kind != Rar5FilterKind::kDelta || filter.channels > 0);
}

absl::Status Rar5Decoder::ReadFilter() {
  // Any more would not be of use to a file, but take memory.
  constexpr size_t kMostFilters = 8192;
  ASSIGN_OR_RETURN(uint32_t lead, FilterNumber());
  ASSIGN_OR_RETURN(uint32_t length, FilterNumber());
  ASSIGN_OR_RETURN(uint32_t kind, input().Take(3));
  FilterUse filter = {.kind = static_cast<Rar5FilterKind>(kind),
                      .begin = unpacked() + lead,
                      .length = length};
  if (filter.kind == Rar5FilterKind::kDelta) {
    ASSIGN_OR_RETURN(uint32_t channels, input().Take(5));
    filter.channels = channels + 1;
  }
  if (!IsRight(filter) || filters_.size() == kMostFilters ||
      (!filters_.empty() &&
       filter.begin < filters_.back().begin + filters_.back().length)) {
    return NotPackedByRar();
  }
  filters_.push_back(filter);
  return absl::OkStatus();
}

std::optional<ByteRange> Rar5Decoder::FirstFilter() const {
  if (filters_.empty()) return std::nullopt;
  const FilterUse &filter = filters_.front();
  return ByteRange{.begin = filter.begin, .end = filter.begin + filter.length};
}

absl::Status Rar5Decoder::RunFilters(uint32_t offset,
                                     std::vector<uint8_t> &data) {
  FilterUse filter = filters_.front();
  filters_.pop_front();
  switch (filter.kind) {
    case Rar5FilterKind::kDelta:
      UndoRarFilter(
          {.kind = Rar3FilterKind::kDelta, .registers = {filter.channels}},
          offset, data);
      break;
    case Rar5FilterKind::kE8:
    case Rar5FilterKind::kE8E9:
      UndoCalls(data, filter.kind == Rar5FilterKind::kE8E9, offset);
      break;
    case Rar5FilterKind::kArm:
      UndoArm(data, offset);
      break;
  }
  return absl::OkStatus();
}

absl::Status Rar5Decoder::SaveState(std::string &state) {
  bool in_block = in_block_ && !is_stopped();
  for (uint64_t number :
       {uint64_t{in_block}, uint64_t{is_last_block_},
        // Within a block it is not far behind the end.
        in_block ? static_cast<uint64_t>(left() + int64_t{padding_}) : 0,
        uint64_t{padding_}, uint64_t{has_codes_}, uint64_t{length_}}) {
    AppendShortNumber(state, number);
  }
  for (uint64_t distance : distances_) AppendShortNumber(state, distance);
  if (has_codes_) state.append(lengths_.begin(), lengths_.end());
  if (!is_stopped()) RETURN_IF_ERROR(input().Save(state));
  AppendShortNumber(state, filters_.size());
  for (const FilterUse &filter : filters_) {
    AppendShortNumber(state, static_cast<uint8_t>(filter.kind));
    AppendShortNumber(state, filter.begin);
    AppendShortNumber(state, filter.length);
    AppendShortNumber(state, filter.channels);
  }
  return absl::OkStatus();
}

absl::Status Rar5Decoder::RestoreState(Decoder &state, Decoder &needed) {
  in_block_ = state.ShortNumber() != 0;
  is_last_block_ = state.ShortNumber() != 0;
  uint64_t block_left = state.ShortNumber();
  uint64_t padding = state.ShortNumber();
  has_codes_ = state.ShortNumber() != 0;
  uint64_t length = state.ShortNumber();
  for (uint64_t &distance : distances_) distance = state.ShortNumber();
  // As long as any copy, and any block.
  constexpr uint64_t kLongest = 0x2000;
  constexpr uint64_t kLongestBlock = uint64_t{1} << 27;
  if (!state.ok || block_left > kLongestBlock || padding > 7 ||
      length > kLongest || (in_block_ && !has_codes_)) {
    return NotPackedByRar();
  }
  length_ = static_cast<uint32_t>(length);
  padding_ = static_cast<uint32_t>(padding);
  if (has_codes_) {
    std::string_view lengths = state.Bytes(lengths_.size());
    if (absl::c_any_of(lengths, [](char bits) {
          return static_cast<uint8_t>(bits) > kRarLongestCode;
        })) {
      return NotPackedByRar();
    }
    absl::c_copy(lengths, lengths_.begin());
    RETURN_IF_ERROR(InitCodes());
  }
  if (!is_stopped()) RETURN_IF_ERROR(input().Restore(state, needed));
  block_end_ = input().position() + block_left - padding_;
  uint64_t before = taken();
  for (uint64_t left = state.ShortNumber(); state.ok && left > 0; --left) {
    uint64_t kind = state.ShortNumber();
    FilterUse filter = {.begin = state.ShortNumber(),
                        .length = state.ShortNumber(),
                        .channels = static_cast<uint32_t>(state.ShortNumber())};
    if (kind > static_cast<uint8_t>(Rar5FilterKind::kArm)) {
      return NotPackedByRar();
    }
    filter.kind = static_cast<Rar5FilterKind>(kind);
    if (!IsRight(filter) || filter.begin < before) return NotPackedByRar();
    before = filter.begin + filter.length;
    filters_.push_back(filter);
  }
  return state.ok ? absl::OkStatus() : NotPackedByRar();
}

double Rar5Seconds(uint64_t packed, uint64_t unpacked) {
  // For each byte, as in DecodeSeconds.
  constexpr double kPacked = 20e-9;
  constexpr double kUnpacked = 5e-9;
  return kPacked * static_cast<double>(packed) +
         kUnpacked * static_cast<double>(unpacked);
}

}  // namespace refold
