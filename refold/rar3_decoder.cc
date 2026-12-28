// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Ppmd7.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"
#include "refold/ppmd_state.h"
#include "refold/rar3_filter_calls.h"
#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"
#include "refold/sdk.h"
#include "refold/window_reads.h"

namespace refold {
namespace {

// Twice of what LZ can reach, as PPMd can reach farther.
constexpr uint64_t kWindow = 2 * uint64_t{kRar3Window};
// As much as a filter is for.
constexpr uint64_t kMostWaiting = uint64_t{256} << 10;

}  // namespace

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
    is_owed_ = false;
    was_used_ = false;
    escape_ = 2;
  }

  // Reads the header of a block, behind its first bit.
  absl::Status Begin(RarInput &input, Rar3PpmdHeader &header) {
    ASSIGN_OR_RETURN(uint32_t flags, input.Take(7));
    header.flags = flags;
    if ((flags & kRar3PpmdNewModel) != 0) {
      ASSIGN_OR_RETURN(uint32_t mebibytes, input.Take(8));
      header.mebibytes = mebibytes;
      if ((flags & kRar3PpmdNewEscape) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      uint32_t order = Rar3PpmdOrderOf(flags);
      if (order < PPMD7_MIN_ORDER) return NotPackedByRar();
      has_model_ = false;
      is_owed_ = false;
      RETURN_IF_ERROR(Allocate(mebibytes));
      Ppmd7_Init(&model_, order);
      has_model_ = true;
    } else {
      if ((flags & kRar3PpmdNewEscape) != 0) {
        ASSIGN_OR_RETURN(escape_, input.Take(8));
      }
      if (!has_model_) return NotPackedByRar();
      if (is_owed_) SaveModel(owed_);
      is_owed_ = false;
    }
    header.escape = static_cast<uint8_t>(escape_);
    was_used_ = true;
    reader_.input = &input;
    bool started = Ppmd7a_RangeDec_Init(&model_.rc.dec);
    RETURN_IF_ERROR(input.status());
    return started ? absl::OkStatus() : NotPackedByRar();
  }

  absl::StatusOr<uint8_t> Next(RarInput &input) {
    const Byte *contexts = model_.HiUnit;
    int symbol = Ppmd7a_DecodeSymbol(&model_);
    // It grows downwards until the model begins anew, for want of memory.
    forgot_ = forgot_ || model_.HiUnit > contexts;
    RETURN_IF_ERROR(input.status());
    if (symbol < 0) return NotPackedByRar();
    return static_cast<uint8_t>(symbol);
  }
  uint32_t escape() const { return escape_; }

  // Whether the model began anew since the last call of ClearForgot.
  bool forgot() const { return forgot_; }
  void ClearForgot() { forgot_ = false; }

  // Whether there is a model that was used since the last Save.
  bool was_used() const { return was_used_; }

  uint64_t taken() const { return reader_.taken; }

  // `is_in_use` says that a block goes on. If not, the model may be of no more
  // use, though it can take many bytes: so it is saved with what the bytes
  // after the checkpoint turn out to need.
  void Save(bool is_in_use, std::string &state) {
    AppendShortNumber(state, escape_);
    owed_.clear();
    was_used_ = is_in_use;
    is_owed_ = !is_in_use && has_model_;
    if (is_in_use) SaveModel(state);
  }
  void SaveNeeded(std::string &needed) const {
    AppendShortNumber(needed, owed_.empty() ? 0 : 1);
    needed += owed_;
  }
  absl::Status Restore(RarInput &input, bool is_in_use, Decoder &state,
                       Decoder &needed) {
    reader_.input = &input;
    escape_ = static_cast<uint8_t>(state.ShortNumber());
    if (is_in_use) RETURN_IF_ERROR(RestoreModel(state));
    if (needed.ShortNumber() != 0) RETURN_IF_ERROR(RestoreModel(needed));
    return absl::OkStatus();
  }

 private:
  struct Reader {
    // First, so that the SDK's pointer to it is a pointer to the whole.
    IByteIn interface;
    RarInput *absl_nullable input;
    uint64_t taken = 0;
  };
  static Byte ReadByte(IByteInPtr interface) {
    auto &reader =
        *reinterpret_cast<Reader *>(const_cast<IByteIn *>(interface));
    ++reader.taken;
    return reader.input->Byte();
  }

  // One less than it has, as the header of a block says it.
  absl::Status Allocate(uint32_t mebibytes) {
    uint32_t size = (mebibytes + 1) << 20;
    bool is_new = model_.Base == nullptr || model_.Size != size;
    if (!Ppmd7_Alloc(&model_, size, SdkAllocator())) {
      return absl::ResourceExhaustedError("No memory for a PPMd model");
    }
    if (is_new) ClearPpmdMemory(model_);
    return absl::OkStatus();
  }
  void SaveModel(std::string &out) const {
    AppendShortNumber(out, (model_.Size >> 20) - 1);
    SavePpmdModel(model_, out);
  }
  absl::Status RestoreModel(Decoder &from) {
    uint64_t mebibytes = from.ShortNumber();
    if (!from.ok || mebibytes > 0xFF) return NotPackedByRar();
    RETURN_IF_ERROR(Allocate(static_cast<uint32_t>(mebibytes)));
    Ppmd7_Init(&model_, PPMD7_MIN_ORDER);
    RETURN_IF_ERROR(RestorePpmdModel(from, model_));
    has_model_ = true;
    return absl::OkStatus();
  }

  Reader reader_;
  // Zeroed, so that a checkpoint has nothing else that was in memory.
  CPpmd7 model_{};
  bool has_model_ = false;
  bool forgot_ = false;
  bool was_used_ = false;
  // Whether there was a checkpoint without the model, which was not used since,
  // and if it was, the model as it was then.
  bool is_owed_ = false;
  std::string owed_;
  uint32_t escape_ = 2;
};

Rar3Decoder::Rar3Decoder()
    : RarDecoder(kWindow, kMostWaiting), ppmd_(std::make_unique<Ppmd>()) {}

Rar3Decoder::~Rar3Decoder() = default;

absl::Status Rar3Decoder::BeginFile() {
  // Where a block of PPMd did not end, its decoder has begun with the old
  // input, which goes now. One of LZ can go on: some files have no mark at
  // their end.
  return in_block_ && is_ppmd_ ? NotPackedByRar() : absl::OkStatus();
}

void Rar3Decoder::Forget() {
  in_block_ = false;
  absl::c_fill(lengths_, uint8_t{0});
  distances_ = {};
  length_ = 0;
  filter_calls_.Forget();
  ppmd_->Forget();
}

absl::Status Rar3Decoder::Unpack(uint64_t goal) {
  size_t filters = filters_.size();
  // It stops where PPMd forgets, so that there can be a checkpoint.
  ppmd_->ClearForgot();
  while (unpacked() < goal && !ended() && filters_.size() == filters &&
         !ppmd_->forgot()) {
    if (!in_block_) {
      RETURN_IF_ERROR(ReadBlockHeader());
    }
    RETURN_IF_ERROR(is_ppmd_ ? UnpackPpmd(goal) : UnpackLz(goal));
  }
  return absl::OkStatus();
}

absl::Status Rar3Decoder::ReadBlockHeader() {
  uint32_t padding = input().SkipToByte().value;
  ASSIGN_OR_RETURN(uint32_t is_ppmd, input().Take(1));
  is_ppmd_ = is_ppmd != 0;
  if (is_ppmd_) {
    Rar3PpmdHeader header = {.padding = padding};
    RETURN_IF_ERROR(ppmd_->Begin(input(), header));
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
  ASSIGN_OR_RETURN(uint32_t keep, input().Take(1));
  spell(keep, 1);
  if (keep == 0) absl::c_fill(lengths_, uint8_t{0});

  std::array<uint8_t, kRar3CodeLengthSymbols> code_lengths = {};
  for (size_t i = 0; i < code_lengths.size(); ++i) {
    ASSIGN_OR_RETURN(uint32_t length, input().Take(4));
    spell(length, 4);
    if (length == 0xF) {
      ASSIGN_OR_RETURN(uint32_t zeros, input().Take(4));
      spell(zeros, 4);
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
    uint32_t ahead = input().Peek(kRarLongestCode);
    ASSIGN_OR_RETURN(size_t symbol, code.Next(input()));
    uint32_t bits = code_lengths[symbol];
    spell(ahead >> (kRarLongestCode - bits), bits);
    if (symbol < 16) {
      lengths_[i] = (lengths_[i] + symbol) & 0xF;
      ++i;
      continue;
    }
    // Two repeat the last length and two are for zeros, one of each for few.
    bool few = symbol % 2 == 0;
    ASSIGN_OR_RETURN(uint32_t count, input().Take(few ? 3 : 7));
    spell(count, few ? 3 : 7);
    count += few ? 3 : 11;
    if (symbol < 18 && i == 0) return NotPackedByRar();
    uint8_t length = symbol < 18 ? lengths_[i - 1] : uint8_t{0};
    for (; count > 0 && i < lengths_.size(); --count) lengths_[i++] = length;
  }

  return InitCodes();
}

absl::Status Rar3Decoder::InitCodes() {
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
  ASSIGN_OR_RETURN(size_t symbol, low_distance_code_.Next(input()));
  if (symbol == kRar3SameLowSymbol) {
    said_same = true;
    low_distance_repeats_ = kRar3SameLowRepeats;
  } else {
    low_distance_ = static_cast<uint32_t>(symbol);
  }
  return low_distance_;
}

absl::StatusOr<uint32_t> Rar3Decoder::Length(size_t symbol) {
  ASSIGN_OR_RETURN(uint32_t more, input().Take(kRar3LengthBases[symbol].bits));
  return kRar3LengthBases[symbol].value + more;
}

absl::Status Rar3Decoder::UnpackLz(uint64_t goal) {
  while (unpacked() < goal) {
    ASSIGN_OR_RETURN(size_t symbol, main_code_.Next(input()));
    if (symbol < 256) {
      auto byte = static_cast<uint8_t>(symbol);
      Tell({.kind = Rar3Step::Kind::kLiteral, .value = byte, .length = 1});
      Put(byte);
      continue;
    }
    if (symbol == kRar3EndSymbol) {
      ASSIGN_OR_RETURN(uint32_t goes_on, input().Take(1));
      if (goes_on != 0) {
        Tell({.kind = Rar3Step::Kind::kLzEnd, .value = 1});
        in_block_ = false;
        return absl::OkStatus();
      }
      ASSIGN_OR_RETURN(uint32_t new_block, input().Take(1));
      Tell({.kind = Rar3Step::Kind::kLzEnd,
            .value = static_cast<uint8_t>(2 * new_block)});
      // Without one, the next solid file uses these codes.
      in_block_ = new_block == 0;
      set_ended(true);
      return absl::OkStatus();
    }
    if (symbol == kRar3FilterSymbol) {
      return ReadFilter([this] { return input().Take(8); });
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
      ASSIGN_OR_RETURN(size_t length_symbol, length_code_.Next(input()));
      ASSIGN_OR_RETURN(length_, Length(length_symbol));
      length_ += kRar3OldLength;
    } else if (symbol < kRar3MatchSymbol) {
      step.kind = Rar3Step::Kind::kShort;
      const Rar3Base &base = kRar3ShortBases[symbol - kRar3ShortSymbol];
      ASSIGN_OR_RETURN(uint32_t more, input().Take(base.bits));
      remember(3, base.value + more + 1);
      length_ = kRar3ShortLength;
    } else {
      step.kind = Rar3Step::Kind::kMatch;
      ASSIGN_OR_RETURN(length_, Length(symbol - kRar3MatchSymbol));
      ASSIGN_OR_RETURN(size_t distance_symbol, distance_code_.Next(input()));
      const Rar3Base &base = kRar3DistanceBases[distance_symbol];
      uint32_t distance = base.value + 1;
      if (base.bits < kRar3LowBits) {
        ASSIGN_OR_RETURN(uint32_t more, input().Take(base.bits));
        distance += more;
      } else {
        ASSIGN_OR_RETURN(uint32_t high, input().Take(base.bits - kRar3LowBits));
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
  uint64_t begin = unpacked();
  auto count = absl::MakeCleanup([&] { ppmd_unpacked_ += unpacked() - begin; });
  while (unpacked() < goal && !ppmd_->forgot()) {
    ASSIGN_OR_RETURN(uint8_t byte, ppmd_->Next(input()));
    if (byte != ppmd_->escape()) {
      Tell({.kind = Rar3Step::Kind::kPpmdLiteral, .value = byte, .length = 1});
      Put(byte);
      continue;
    }
    ASSIGN_OR_RETURN(uint8_t code, ppmd_->Next(input()));
    switch (code) {
      case kRar3PpmdNewBlock:
      case kRar3PpmdEndOfFile:
        Tell({.kind = Rar3Step::Kind::kPpmdEnd, .value = code});
        in_block_ = false;
        set_ended(code == kRar3PpmdEndOfFile);
        return absl::OkStatus();
      case kRar3PpmdFilter:
        return ReadFilter([this]() -> absl::StatusOr<uint32_t> {
          ASSIGN_OR_RETURN(uint8_t next, ppmd_->Next(input()));
          return next;
        });
      case kRar3PpmdCopy: {
        uint32_t distance = 0;
        for (int i = 0; i < 3; ++i) {
          ASSIGN_OR_RETURN(uint8_t part, ppmd_->Next(input()));
          distance = distance << 8 | part;
        }
        distance += kRar3PpmdCopyDistance;
        ASSIGN_OR_RETURN(uint32_t length, ppmd_->Next(input()));
        length += kRar3PpmdCopyLength;
        Tell({.kind = Rar3Step::Kind::kPpmdCopy,
              .length = length,
              .distance = distance});
        Copy(distance, length);
        break;
      }
      case kRar3PpmdRun: {
        ASSIGN_OR_RETURN(uint32_t length, ppmd_->Next(input()));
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
  if (filters_.size() == kMostFilters) return NotPackedByRar();
  ASSIGN_OR_RETURN(Rar3FilterUse filter, filter_calls_.Read(call, unpacked()));
  if (filters_.size() >= kMostTogether &&
      filters_[filters_.size() - kMostTogether].begin == filter.begin) {
    return NotPackedByRar();
  }
  // It must not be for bytes before those of the last one.
  if (!filters_.empty() && filter.begin < filters_.back().begin) {
    return NotPackedByRar();
  }
  filters_.push_back(filter);
  return absl::OkStatus();
}

std::optional<ByteRange> Rar3Decoder::FirstFilter() const {
  if (filters_.empty()) return std::nullopt;
  const Rar3FilterUse &filter = filters_.front();
  return ByteRange{.begin = filter.begin, .end = filter.begin + filter.length};
}

absl::Status Rar3Decoder::RunFilters(uint32_t offset,
                                     std::vector<uint8_t> &data) {
  uint64_t begin = filters_.front().begin;
  while (!filters_.empty() && filters_.front().begin == begin) {
    Rar3FilterUse filter = filters_.front();
    filters_.pop_front();
    if (filter.length != data.size()) return NotPackedByRar();
    UndoRarFilter(filter, offset, data);
    // A filter of nothing says nothing of the next one.
    if (data.empty()) break;
  }
  return absl::OkStatus();
}

ByteSource::Forgets Rar3Decoder::forgets() const {
  // Also behind a block, as the next one may go on with the model: each of many
  // small files ends one. But a model may also have been left for good.
  if (!ppmd_->was_used()) return ByteSource::Forgets::kNever;
  return ppmd_->forgot() && is_drained() ? ByteSource::Forgets::kJustNow
                                         : ByteSource::Forgets::kLater;
}

double Rar3Decoder::Seconds(uint64_t packed, uint64_t unpacked) const {
  return Rar3Seconds(packed, unpacked, ppmd_->taken(), ppmd_unpacked_);
}

absl::Status Rar3Decoder::SaveState(std::string &state) {
  for (uint64_t number : {uint64_t{in_block_}, uint64_t{is_ppmd_},
                          uint64_t{length_}, uint64_t{low_distance_},
                          static_cast<uint64_t>(low_distance_repeats_)}) {
    AppendShortNumber(state, number);
  }
  for (uint32_t distance : distances_) AppendShortNumber(state, distance);
  state.append(lengths_.begin(), lengths_.end());
  // Nothing more is read of a file that ended.
  if (!ended()) RETURN_IF_ERROR(input().Save(state));
  ppmd_->Save(in_block_ && is_ppmd_, state);
  filter_calls_.Save(state);
  AppendShortNumber(state, filters_.size());
  for (const Rar3FilterUse &filter : filters_) {
    AppendShortNumber(state, static_cast<uint8_t>(filter.kind));
    AppendShortNumber(state, filter.begin);
    AppendShortNumber(state, filter.length);
    for (uint32_t value : filter.registers) AppendShortNumber(state, value);
  }
  return absl::OkStatus();
}

void Rar3Decoder::SaveStateNeeded(std::string &needed) {
  ppmd_->SaveNeeded(needed);
}

absl::Status Rar3Decoder::RestoreState(Decoder &state, Decoder &needed) {
  in_block_ = state.ShortNumber() != 0;
  is_ppmd_ = state.ShortNumber() != 0;
  uint64_t length = state.ShortNumber();
  uint64_t low_distance = state.ShortNumber();
  uint64_t repeats = state.ShortNumber();
  for (uint32_t &distance : distances_) {
    distance = static_cast<uint32_t>(state.ShortNumber());
  }
  std::string_view lengths = state.Bytes(lengths_.size());
  // As long as any copy.
  constexpr uint64_t kLongest = 0x1000;
  if (!state.ok || length > kLongest || low_distance >= kRar3SameLowSymbol ||
      repeats > kRar3SameLowRepeats || absl::c_any_of(lengths, [](char bits) {
        return static_cast<uint8_t>(bits) > kRarLongestCode;
      })) {
    return NotPackedByRar();
  }
  length_ = static_cast<uint32_t>(length);
  low_distance_ = static_cast<uint32_t>(low_distance);
  low_distance_repeats_ = static_cast<int>(repeats);
  absl::c_copy(lengths, lengths_.begin());
  // Behind damage they may be no codes. The next block has its own.
  if (in_block_ && !is_ppmd_) RETURN_IF_ERROR(InitCodes());
  if (!ended()) RETURN_IF_ERROR(input().Restore(state, needed));
  RETURN_IF_ERROR(
      ppmd_->Restore(input(), in_block_ && is_ppmd_, state, needed));
  RETURN_IF_ERROR(filter_calls_.Restore(state));
  uint64_t before = taken();
  for (uint64_t left = state.ShortNumber(); state.ok && left > 0; --left) {
    Rar3FilterUse filter;
    uint64_t kind = state.ShortNumber();
    filter.begin = state.ShortNumber();
    filter.length = state.ShortNumber();
    for (uint32_t &value : filter.registers) {
      value = static_cast<uint32_t>(state.ShortNumber());
    }
    if (kind > static_cast<uint8_t>(Rar3FilterKind::kAudio))
      return NotPackedByRar();
    filter.kind = static_cast<Rar3FilterKind>(kind);
    if (!IsRight(filter) || filter.begin < before) return NotPackedByRar();
    before = filter.begin;
    filters_.push_back(filter);
  }
  return state.ok ? absl::OkStatus() : NotPackedByRar();
}

double Rar3Seconds(uint64_t packed, uint64_t unpacked, uint64_t ppmd_packed,
                   uint64_t ppmd_unpacked) {
  // For each byte, as in DecodeSeconds.
  constexpr double kLzPacked = 20e-9;
  constexpr double kLzUnpacked = 5e-9;
  constexpr double kPpmdPacked = 1000e-9;
  constexpr double kPpmdUnpacked = 60e-9;
  return kLzPacked * static_cast<double>(packed) +
         kLzUnpacked * static_cast<double>(unpacked) +
         kPpmdPacked * static_cast<double>(ppmd_packed) +
         kPpmdUnpacked * static_cast<double>(ppmd_unpacked);
}

}  // namespace refold
