// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_writer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "bedrock/status.h"
#include "refold/rar3_format.h"
#include "refold/rar3_ppmd_writer.h"
#include "refold/rar3_steps.h"

namespace refold {
namespace {

using Kind = Rar3Step::Kind;
using Block = Rar3Writer::State::Block;

absl::Status Damaged() {
  return absl::DataLossError("Not a step that a packed rar file can say");
}

}  // namespace

absl::Status Rar3Writer::Code::Init(std::span<const uint8_t> lengths) {
  words_ = {};
  uint32_t next = 0;
  for (uint32_t length = 1; length <= kRar3LongestCode; ++length) {
    next <<= 1;
    for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
      if (lengths[symbol] != length) continue;
      if (next >> length != 0) return Damaged();
      words_[symbol] = {.value = next++, .count = length};
    }
  }
  return absl::OkStatus();
}

absl::Status Rar3Writer::InitCodes() {
  std::span<const uint8_t> rest = state_.lengths;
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

void Rar3Writer::Bits(Rar3Bits bits) {
  // At most 7 and 32.
  uint64_t all = uint64_t{state_.bits} << bits.count | bits.value;
  uint32_t count = state_.bit_count + bits.count;
  while (count >= 8) {
    count -= 8;
    out_.push_back(static_cast<uint8_t>(all >> count));
  }
  state_.bits = static_cast<uint32_t>(all & ((1U << count) - 1));
  state_.bit_count = count;
}

bool Rar3Writer::Symbol(const Code &code, size_t symbol) {
  Rar3Bits bits = code[symbol];
  Bits(bits);
  return bits.count > 0;
}

template <size_t kSize>
bool Rar3Writer::Value(const Code &code, size_t first_symbol,
                       const std::array<Rar3Base, kSize> &bases,
                       uint32_t value) {
  uint32_t symbol = Rar3SymbolOf(bases, value);
  uint32_t more = value - bases[symbol].value;
  if (more >> bases[symbol].bits != 0) return false;
  if (!Symbol(code, first_symbol + symbol)) return false;
  Bits({.value = more, .count = bases[symbol].bits});
  return true;
}

void Rar3Writer::Begin(bool solid) {
  if (solid) return;
  state_ = State();
  ppmd_.Forget();
}

void Rar3Writer::End(uint32_t padding) {
  if (state_.bit_count == 0) return;
  uint32_t count = 8 - state_.bit_count;
  Bits({.value = padding & ((1U << count) - 1), .count = count});
}

absl::Status Rar3Writer::PutLzBlock(const Rar3LzHeader &header) {
  if (state_.block != Block::kNone) return Damaged();
  End(header.padding);
  Bits({.value = 0, .count = 1});
  for (const Rar3Bits &bits : header.spelling) {
    if (bits.count > kRar3LongestCode || bits.value >> bits.count != 0) {
      return Damaged();
    }
    Bits(bits);
  }
  state_.lengths = header.lengths;
  state_.low = 0;
  state_.low_repeats = 0;
  RETURN_IF_ERROR(InitCodes());
  state_.block = Block::kLz;
  return absl::OkStatus();
}

absl::Status Rar3Writer::PutPpmdBlock(const Rar3PpmdHeader &header) {
  if (state_.block != Block::kNone || header.flags >= 0x80) return Damaged();
  End(header.padding);
  out_.push_back(static_cast<uint8_t>(0x80 | header.flags));
  if ((header.flags & kRar3PpmdNewModel) != 0) {
    if (header.mebibytes >= 256) return Damaged();
    out_.push_back(static_cast<uint8_t>(header.mebibytes));
    RETURN_IF_ERROR(
        ppmd_.NewModel(Rar3PpmdOrderOf(header.flags), header.mebibytes + 1));
  }
  if (!ppmd_.has_model()) return Damaged();
  if ((header.flags & kRar3PpmdNewEscape) != 0) {
    state_.escape = header.escape;
    out_.push_back(header.escape);
  }
  ppmd_.BeginBlock();
  state_.block = Block::kPpmd;
  return absl::OkStatus();
}

absl::Status Rar3Writer::PutStep(const Rar3Step &step) {
  switch (state_.block) {
    case Block::kNone:
      return Damaged();
    case Block::kLz:
      return PutLz(step) ? absl::OkStatus() : Damaged();
    case Block::kPpmd:
      break;
  }
  symbols_.clear();
  PpmdSymbols(step, state_.escape, symbols_);
  if (symbols_.empty()) return Damaged();
  PutPpmd();
  if (step.kind == Kind::kPpmdEnd) {
    ppmd_.EndBlock();
    state_.block = Block::kNone;
  }
  return absl::OkStatus();
}

bool Rar3Writer::PutLz(const Rar3Step &step) {
  switch (step.kind) {
    case Kind::kLiteral:
      return Symbol(main_code_, step.value);
    case Kind::kRepeat:
      return Symbol(main_code_, kRar3RepeatSymbol);
    case Kind::kOldDistance:
      return step.value < kRar3ShortSymbol - kRar3OldDistanceSymbol &&
             step.length >= kRar3OldLength &&
             Symbol(main_code_, kRar3OldDistanceSymbol + step.value) &&
             Value(length_code_, 0, kRar3LengthBases,
                   step.length - kRar3OldLength);
    case Kind::kShort:
      return step.distance > 0 && step.length == kRar3ShortLength &&
             Value(main_code_, kRar3ShortSymbol, kRar3ShortBases,
                   step.distance - 1);
    case Kind::kMatch: {
      uint32_t least = kRar3MatchLength + Rar3FarLength(step.distance);
      return step.distance > 0 && step.length >= least &&
             Value(main_code_, kRar3MatchSymbol, kRar3LengthBases,
                   step.length - least) &&
             PutDistance(step);
    }
    case Kind::kLzEnd:
      if (step.value > 2 || !Symbol(main_code_, kRar3EndSymbol)) return false;
      if (step.value == 1) {
        Bits({.value = 1, .count = 1});
      } else {
        Bits({.value = step.value / 2U, .count = 2});
      }
      if (step.value != 0) state_.block = Block::kNone;
      return true;
    case Kind::kPpmdLiteral:
    case Kind::kPpmdRun:
    case Kind::kPpmdCopy:
    case Kind::kPpmdEnd:
      break;
  }
  return false;
}

bool Rar3Writer::PutDistance(const Rar3Step &step) {
  uint32_t value = step.distance - 1;
  uint32_t symbol = Rar3SymbolOf(kRar3DistanceBases, value);
  Rar3Base base = kRar3DistanceBases[symbol];
  if (base.bits < kRar3LowBits) {
    return Value(distance_code_, 0, kRar3DistanceBases, value);
  }
  uint32_t more = value - base.value;
  if (more >> base.bits != 0) return false;
  if (!Symbol(distance_code_, symbol)) return false;
  Bits({.value = more >> kRar3LowBits, .count = base.bits - kRar3LowBits});
  uint32_t low = more & ((1U << kRar3LowBits) - 1);
  if (state_.low_repeats > 0) {
    --state_.low_repeats;
    return low == state_.low && !step.same_low;
  }
  if (step.same_low) {
    state_.low_repeats = kRar3SameLowRepeats;
    return low == state_.low && Symbol(low_distance_code_, kRar3SameLowSymbol);
  }
  state_.low = low;
  return Symbol(low_distance_code_, low);
}

absl::Status Rar3Writer::PutFilter(std::span<const uint8_t> call) {
  switch (state_.block) {
    case Block::kNone:
      return Damaged();
    case Block::kLz:
      if (!Symbol(main_code_, kRar3FilterSymbol)) return Damaged();
      for (uint8_t byte : call) Bits({.value = byte, .count = 8});
      return absl::OkStatus();
    case Block::kPpmd:
      symbols_.clear();
      PpmdSymbols(call, state_.escape, symbols_);
      PutPpmd();
      return absl::OkStatus();
  }
}

void Rar3Writer::PutPpmd() {
  for (uint8_t symbol : symbols_) ppmd_.Put(symbol);
}

void Rar3Writer::PpmdSymbols(const Rar3Step &step, uint8_t escape,
                             std::vector<uint8_t> &symbols) {
  switch (step.kind) {
    case Kind::kPpmdLiteral:
      symbols.push_back(step.value);
      if (step.value == escape) symbols.push_back(kRar3PpmdEscape);
      break;
    case Kind::kPpmdRun:
      if (step.length < kRar3PpmdRunLength ||
          step.length > kRar3PpmdRunLength + 255) {
        break;
      }
      symbols.insert(symbols.end(),
                     {escape, kRar3PpmdRun,
                      static_cast<uint8_t>(step.length - kRar3PpmdRunLength)});
      break;
    case Kind::kPpmdCopy: {
      uint32_t distance = step.distance - kRar3PpmdCopyDistance;
      if (step.distance < kRar3PpmdCopyDistance || distance >> 24 != 0 ||
          step.length < kRar3PpmdCopyLength ||
          step.length > kRar3PpmdCopyLength + 255) {
        break;
      }
      symbols.insert(
          symbols.end(),
          {escape, kRar3PpmdCopy, static_cast<uint8_t>(distance >> 16),
           static_cast<uint8_t>(distance >> 8), static_cast<uint8_t>(distance),
           static_cast<uint8_t>(step.length - kRar3PpmdCopyLength)});
      break;
    }
    case Kind::kPpmdEnd:
      if (step.value != kRar3PpmdNewBlock && step.value != kRar3PpmdEndOfFile) {
        break;
      }
      symbols.insert(symbols.end(), {escape, step.value});
      break;
    case Kind::kLiteral:
    case Kind::kRepeat:
    case Kind::kOldDistance:
    case Kind::kShort:
    case Kind::kMatch:
    case Kind::kLzEnd:
      break;
  }
}

void Rar3Writer::PpmdSymbols(std::span<const uint8_t> call, uint8_t escape,
                             std::vector<uint8_t> &symbols) {
  symbols.insert(symbols.end(), {escape, kRar3PpmdFilter});
  symbols.insert(symbols.end(), call.begin(), call.end());
}

Rar3Writer::State Rar3Writer::state() const {
  State state = state_;
  if (state.block == Block::kPpmd) state.coder = ppmd_.coder();
  return state;
}

absl::Status Rar3Writer::Resume(const State &state) {
  constexpr uint32_t kLows = 1U << kRar3LowBits;
  // PPMd's coder makes the range at least this large after each symbol, and
  // would never end with a small one.
  constexpr uint32_t kLeastRange = 1U << 15;
  if (state.block > Block::kPpmd || state.bit_count >= 8 ||
      state.bits >> state.bit_count != 0 || state.low >= kLows ||
      state.low_repeats < 0 || state.low_repeats > kRar3SameLowRepeats ||
      absl::c_any_of(state.lengths, [](uint8_t length) {
        return length > kRar3LongestCode;
      })) {
    return Damaged();
  }
  state_ = state;
  RETURN_IF_ERROR(InitCodes());
  if (state.block == Block::kPpmd) {
    if (!ppmd_.has_model() || state.coder.range < kLeastRange) {
      return Damaged();
    }
    ppmd_.set_coder(state.coder);
  }
  return absl::OkStatus();
}

}  // namespace refold
