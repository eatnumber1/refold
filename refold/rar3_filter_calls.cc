// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_filter_calls.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/encoding.h"
#include "refold/rar3_filters.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The flags of a call's first byte, above how many bytes it has.
constexpr uint8_t kSize = 0x07;
constexpr uint8_t kHasRegisters = 0x10;
constexpr uint8_t kHasLength = 0x20;
constexpr uint8_t kIsFar = 0x40;
constexpr uint8_t kHasNumber = 0x80;
constexpr uint32_t kFar = 258;
// Any more would not be of use to a file, but take memory.
constexpr size_t kMostPrograms = 1024;
// What the low bits are if the size has one or two bytes of its own.
constexpr uint8_t kSizeOfOne = 6;
constexpr uint8_t kSizeOfTwo = 7;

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

size_t Rar3FilterCallHead(uint8_t flags) {
  uint8_t size = flags & kSize;
  return size < kSizeOfOne ? 1 : size == kSizeOfOne ? 2 : 3;
}

size_t Rar3FilterCallSize(std::span<const uint8_t> head) {
  uint8_t size = head[0] & kSize;
  if (size == kSizeOfOne) return size_t{2} + 7 + head[1];
  if (size == kSizeOfTwo) return 3 + (size_t{head[1]} << 8 | head[2]);
  return size_t{2} + size;
}

bool IsRight(const Rar3FilterUse &filter) {
  // RAR runs a filter in so much memory. Those that do not change the bytes in
  // place have room for half as many.
  constexpr uint64_t kFilterMemory = uint64_t{256} << 10;
  bool in_place = filter.kind == Rar3FilterKind::kE8 ||
                  filter.kind == Rar3FilterKind::kE8E9 ||
                  filter.kind == Rar3FilterKind::kItanium;
  return filter.length <= (in_place ? kFilterMemory : kFilterMemory / 2) &&
         (filter.kind != Rar3FilterKind::kRgb || filter.registers[0] >= 3);
}

void Rar3FilterCalls::Forget() {
  programs_.clear();
  last_ = 0;
}

absl::StatusOr<Rar3FilterUse> Rar3FilterCalls::Read(
    std::span<const uint8_t> call, uint64_t unpacked) {
  if (call.empty() || call.size() < Rar3FilterCallHead(call[0]) ||
      call.size() != Rar3FilterCallSize(call)) {
    return Damaged();
  }
  uint8_t flags = call[0];
  std::span<const uint8_t> bytes = call.subspan(Rar3FilterCallHead(flags));
  MemoryBits bits(bytes);
  if ((flags & kHasNumber) != 0) {
    uint32_t number = bits.Number();
    if (number == 0) {
      programs_.clear();
    } else {
      --number;
    }
    last_ = number;
  }
  if (last_ > programs_.size() || last_ == kMostPrograms) return Damaged();
  bool is_new = last_ == programs_.size();
  Rar3FilterUse filter;
  filter.begin = unpacked + bits.Number();
  if ((flags & kIsFar) != 0) filter.begin += kFar;
  uint32_t length = is_new ? 0 : programs_[last_].last_length;
  if ((flags & kHasLength) != 0) length = bits.Number();
  filter.length = length;
  if ((flags & kHasRegisters) != 0) {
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
      Rar3FilterKind kind;
    };
    constexpr std::array<Known, 6> kKnown = {
        {{.crc32 = 0xAD576887, .size = 53, .kind = Rar3FilterKind::kE8},
         {.crc32 = 0x3CD7E57E, .size = 57, .kind = Rar3FilterKind::kE8E9},
         {.crc32 = 0x3769893F, .size = 120, .kind = Rar3FilterKind::kItanium},
         {.crc32 = 0x0E06077D, .size = 29, .kind = Rar3FilterKind::kDelta},
         {.crc32 = 0x1C2C5DC8, .size = 149, .kind = Rar3FilterKind::kRgb},
         {.crc32 = 0xBC85E701, .size = 216, .kind = Rar3FilterKind::kAudio}}};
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
  Program &program = programs_[last_];
  program.last_length = length;
  filter.kind = program.kind;
  if (!IsRight(filter)) return Damaged();
  return filter;
}

void Rar3FilterCalls::Save(std::string &state) const {
  AppendShortNumber(state, last_);
  AppendShortNumber(state, programs_.size());
  for (const Program &program : programs_) {
    AppendShortNumber(state, static_cast<uint8_t>(program.kind));
    AppendShortNumber(state, program.last_length);
  }
}

absl::Status Rar3FilterCalls::Restore(Decoder &state) {
  Forget();
  last_ = state.ShortNumber();
  uint64_t count = state.ShortNumber();
  if (count > kMostPrograms) return Damaged();
  for (; state.ok && count > 0; --count) {
    uint64_t kind = state.ShortNumber();
    uint64_t length = state.ShortNumber();
    if (kind > static_cast<uint8_t>(Rar3FilterKind::kAudio) ||
        length > std::numeric_limits<uint32_t>::max()) {
      return Damaged();
    }
    programs_.push_back({.kind = static_cast<Rar3FilterKind>(kind),
                         .last_length = static_cast<uint32_t>(length)});
  }
  return state.ok ? absl::OkStatus() : Damaged();
}

}  // namespace refold
