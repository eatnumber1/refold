// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of RAR's filters, both ways. They are apart from the loops around
// them so that they can be proven (refold/core/proof/rar3_filter_proof.cc).
#ifndef REFOLD_RAR3_FILTER_STEPS_H_
#define REFOLD_RAR3_FILTER_STEPS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

constexpr uint32_t LoadRar3Field(std::span<const uint8_t, 4> bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 |
         uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

constexpr void StoreRar3Field(std::span<uint8_t, 4> bytes, uint32_t value) {
  bytes[0] = static_cast<uint8_t>(value);
  bytes[1] = static_cast<uint8_t>(value >> 8);
  bytes[2] = static_cast<uint8_t>(value >> 16);
  bytes[3] = static_cast<uint8_t>(value >> 24);
}

// How large RAR takes a program to be, for a distance that it has no place for.
inline constexpr uint32_t kRar3ProgramSize = 1U << 24;
inline constexpr uint32_t kRar3Negative = 1U << 31;

// The distance of a call at `place` that was packed as `address`.
constexpr uint32_t UndoRar3Call(uint32_t address, uint32_t place) {
  if ((address & kRar3Negative) != 0) {
    return ((address + place) & kRar3Negative) == 0 ? address + kRar3ProgramSize
                                                    : address;
  }
  return address < kRar3ProgramSize ? address - place : address;
}

// What to pack for the distance. Each has one number that is undone to it, as
// long as the place is less than 2^31.
constexpr uint32_t ApplyRar3Call(uint32_t distance, uint32_t place) {
  uint32_t absolute = distance + place;
  if (absolute < kRar3ProgramSize) return absolute;
  // It takes the number that the others leave over.
  uint32_t other = distance - kRar3ProgramSize;
  bool is_left =
      (other & kRar3Negative) != 0 && ((other + place) & kRar3Negative) == 0;
  return is_left ? other : distance;
}

// The bytes that a bundle of three instructions of Itanium has.
inline constexpr size_t kRar3Bundle = 16;

// Where the parts of its instructions are, in bits: the place that a branch
// goes to, and behind it what says that it is one.
inline constexpr size_t kRar3FieldBits = 20;
constexpr size_t Rar3FieldBit(size_t slot) { return slot * 41 + 18; }
constexpr size_t Rar3OpcodeBit(size_t slot) { return slot * 41 + 42; }

inline constexpr uint32_t kRar3FieldMask = (1U << kRar3FieldBits) - 1;

// The field in `slot`, and another in its place.
constexpr uint32_t GetRar3Place(std::span<const uint8_t, kRar3Bundle> bytes,
                                size_t slot) {
  size_t bit = Rar3FieldBit(slot);
  return LoadRar3Field(bytes.subspan(bit / 8).first<4>()) >> (bit % 8) &
         kRar3FieldMask;
}
constexpr void SetRar3Place(std::span<uint8_t, kRar3Bundle> bytes, size_t slot,
                            uint32_t place) {
  size_t bit = Rar3FieldBit(slot);
  std::span<uint8_t, 4> field = bytes.subspan(bit / 8).first<4>();
  uint32_t others = LoadRar3Field(field) & ~(kRar3FieldMask << (bit % 8));
  StoreRar3Field(field, others | place << (bit % 8));
}

// A place, relative to the bundle with this number if `undo`, else absolute.
constexpr uint32_t MoveRar3Place(uint32_t place, uint32_t bundle, bool undo) {
  return (undo ? place - bundle : place + bundle) & kRar3FieldMask;
}

constexpr bool IsRar3Branch(std::span<const uint8_t, kRar3Bundle> bytes,
                            size_t slot) {
  // The opcode is within one byte.
  size_t bit = Rar3OpcodeBit(slot);
  return (bytes[bit / 8] >> (bit % 8) & 0xF) == 5;
}

// Moves the places of the branches in a bundle, whose template says which slots
// can have one.
constexpr void MoveRar3Bundle(std::span<uint8_t, kRar3Bundle> bytes,
                              uint32_t bundle, bool undo) {
  constexpr std::array<uint8_t, 16> kSlots = {4, 4, 6, 6, 0, 0, 7, 7,
                                              4, 4, 0, 0, 4, 4, 0, 0};
  int type = (bytes[0] & 0x1F) - 0x10;
  if (type < 0) return;
  for (size_t slot = 0; slot < 3; ++slot) {
    if ((kSlots[static_cast<size_t>(type)] >> slot & 1) == 0) continue;
    if (!IsRar3Branch(bytes, slot)) continue;
    SetRar3Place(bytes, slot,
                 MoveRar3Place(GetRar3Place(bytes, slot), bundle, undo));
  }
}

// Red or blue, which are packed without green.
constexpr uint8_t MoveRar3Colour(uint8_t colour, uint8_t green, bool undo) {
  return static_cast<uint8_t>(undo ? colour + green : colour - green);
}

// A byte that is packed as what it is less than foreseen, or, if `undo`, the
// byte that `byte` was packed for. `predictor` learns from the byte itself both
// ways, so both foresee the same.
template <typename Predictor>
constexpr uint8_t MoveRar3Byte(Predictor &predictor, uint8_t byte, bool undo) {
  uint8_t predicted = predictor.Predict();
  auto other = static_cast<uint8_t>(predicted - byte);
  predictor.Update(predicted, undo ? other : byte);
  return other;
}

}  // namespace refold

#endif  // REFOLD_RAR3_FILTER_STEPS_H_
