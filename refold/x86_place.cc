// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/x86_place.h"

#include <array>
#include <cstdint>

namespace refold {
namespace {

bool IsIn(uint32_t value, uint32_t first, uint32_t last) {
  return value >= first && value <= last;
}

// How many bytes the number has that ends an instruction.
uint32_t NumberBytes(uint32_t operation, bool is_short) {
  uint32_t word = is_short ? 2 : 4;
  if (operation < 0x40) {
    uint32_t form = operation & 7;
    return form == 4 ? 1 : form == 5 ? word : 0;
  }
  if (operation < 0x100) {
    if (IsIn(operation, 0x70, 0x7F) || IsIn(operation, 0xB0, 0xB7) ||
        IsIn(operation, 0xE0, 0xE7)) {
      return 1;
    }
    if (IsIn(operation, 0xB8, 0xBF)) return word;
    if (IsIn(operation, 0xA0, 0xA3)) return 4;
    switch (operation) {
      case 0x68:
      case 0x69:
      case 0x81:
      case 0xA9:
      case 0xC7:
        return word;
      case 0xE8:
      case 0xE9:
        return 4;
      case 0x6A:
      case 0x6B:
      case 0x80:
      case 0x83:
      case 0xA8:
      case 0xC0:
      case 0xC1:
      case 0xC6:
      case 0xCD:
      case 0xD4:
      case 0xD5:
      case 0xEB:
        return 1;
      case 0xC2:
      case 0xCA:
        return 2;
      case 0xC8:
        return 3;
      case 0x9A:
      case 0xEA:
        return 6;
      default:
        return 0;
    }
  }
  if (IsIn(operation, 0x180, 0x18F)) return 4;
  switch (operation) {
    case 0x170:
    case 0x171:
    case 0x172:
    case 0x173:
    case 0x1A4:
    case 0x1AC:
    case 0x1BA:
    case 0x1C2:
    case 0x1C4:
    case 0x1C5:
    case 0x1C6:
      return 1;
    default:
      return 0;
  }
}

// Whether a byte follows that says what the operands are.
bool HasOperands(uint32_t operation) {
  if (operation < 0x40) return (operation & 7) < 4;
  if (operation < 0x100) {
    return IsIn(operation, 0x80, 0x8F) || IsIn(operation, 0xC4, 0xC7) ||
           IsIn(operation, 0xD0, 0xD3) || IsIn(operation, 0xD8, 0xDF) ||
           operation == 0x62 || operation == 0x63 || operation == 0x69 ||
           operation == 0x6B || operation == 0xC0 || operation == 0xC1 ||
           operation == 0xF6 || operation == 0xF7 || operation == 0xFE ||
           operation == 0xFF;
  }
  uint32_t second = operation & 0xFF;
  return !(IsIn(second, 0x80, 0x8F) || IsIn(second, 0xC8, 0xCF) ||
           IsIn(second, 0x05, 0x09) || IsIn(second, 0x30, 0x37) ||
           IsIn(second, 0xA0, 0xA2) || IsIn(second, 0xA8, 0xAA) ||
           second == 0x0B || second == 0x77);
}

}  // namespace

void X86Place::Next() {
  before_ = before_ << 12 | (operands_ >> 6) << 9 | operation_;
  operands_before_ = operands_;
  part_ = Part::kOperation;
  is_short_ = false;
  has_prefix_ = false;
  operation_ = 0;
  operands_ = 0;
  scale_ = 0;
}

void X86Place::AfterOperands() {
  if (distance_ != 0) {
    part_ = Part::kDistance;
  } else if (number_ != 0) {
    part_ = Part::kNumber;
  } else {
    Next();
  }
}

void X86Place::BeginOperation(uint32_t operation) {
  operation_ = operation;
  number_ = NumberBytes(operation, is_short_);
  if (HasOperands(operation)) {
    part_ = Part::kOperands;
  } else {
    AfterOperands();
  }
}

void X86Place::Add(uint8_t byte) {
  switch (part_) {
    case Part::kOperation:
      switch (byte) {
        case 0x66:
          is_short_ = true;
          return;
        case 0x26:
        case 0x2E:
        case 0x36:
        case 0x3E:
        case 0x64:
        case 0x65:
        case 0x67:
        case 0xF0:
        case 0xF2:
        case 0xF3:
          has_prefix_ = true;
          return;
        case 0x0F:
          part_ = Part::kSecond;
          return;
        default:
          BeginOperation(byte);
          return;
      }
    case Part::kSecond:
      BeginOperation(0x100U | byte);
      return;
    case Part::kOperands: {
      operands_ = byte;
      uint32_t mode = byte >> 6;
      uint32_t base = byte & 7;
      // TEST has a number, unlike the others of its group.
      if ((operation_ == 0xF6 || operation_ == 0xF7) && (byte & 0x38) <= 8) {
        number_ = operation_ == 0xF6 ? 1 : is_short_ ? 2 : 4;
      }
      distance_ = mode == 1 ? 1 : mode == 2 ? 4 : 0;
      if (mode != 3 && base == 4) {
        part_ = Part::kScale;
        return;
      }
      if (mode == 0 && base == 5) distance_ = 4;
      AfterOperands();
      return;
    }
    case Part::kScale:
      scale_ = byte;
      if ((byte & 7) == 5 && operands_ >> 6 == 0) distance_ = 4;
      AfterOperands();
      return;
    case Part::kDistance:
      if (--distance_ == 0) AfterOperands();
      return;
    case Part::kNumber:
      if (--number_ == 0) Next();
      return;
  }
}

std::array<uint64_t, X86Place::kContexts> X86Place::Contexts() const {
  uint64_t place = static_cast<uint64_t>(part_) | uint64_t{distance_} << 3 |
                   uint64_t{number_} << 6 | uint64_t{is_short_} << 9 |
                   uint64_t{has_prefix_} << 10;
  uint64_t operation = place | uint64_t{operation_} << 12;
  uint64_t all = operation | uint64_t{operands_} << 21 | uint64_t{scale_} << 29;
  // The products keep the two apart, but for a few that look alike.
  constexpr uint64_t kApart = 0x9E37'79B9'7F4A'7C15;
  auto with = [&](uint64_t here, uint64_t before) {
    return here * kApart ^ before;
  };
  return {
      place,
      operation | uint64_t{operands_ & 0xC7U} << 21,
      all,
      with(all, before_ & 0xFFF),
      with(all, before_ & 0xFF'FFFF),
      with(operation, before_ & 0xF'FFFF'FFFF),
      with(operation, before_),
      with(place, (before_ & 0x1F'F1FF) | uint64_t{operands_before_} << 24)};
}

}  // namespace refold
