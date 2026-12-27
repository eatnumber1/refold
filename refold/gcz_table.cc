// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gcz_table.h"

#include <cstdint>
#include <optional>

namespace refold {
namespace {

constexpr unsigned kKindBits = 2;

}  // namespace

bool HasStoredBit(GczBlockKind kind) {
  return kind == GczBlockKind::kStored || kind == GczBlockKind::kOtherStored;
}

GczBlockKind InRest(GczBlockKind kind) {
  return HasStoredBit(kind) ? GczBlockKind::kOtherStored : GczBlockKind::kOther;
}

std::optional<GczBlock> ReadGczBlock(uint64_t pointer, uint64_t next,
                                     uint64_t begin) {
  uint64_t end = next & ~kGczStoredBit;
  if ((pointer & ~kGczStoredBit) != begin || end <= begin ||
      end - begin > kMaxGczPackedBytes) {
    return std::nullopt;
  }
  return GczBlock{.size = static_cast<uint32_t>(end - begin),
                  .kind = (pointer & kGczStoredBit) != 0
                              ? GczBlockKind::kStored
                              : GczBlockKind::kPacked};
}

uint64_t MakeGczPointer(uint64_t begin, GczBlockKind kind) {
  return begin | (HasStoredBit(kind) ? kGczStoredBit : 0);
}

uint32_t CodeGczBlock(GczBlock block) {
  return (block.size << kKindBits) | static_cast<uint32_t>(block.kind);
}

std::optional<GczBlock> DecodeGczBlock(uint32_t code) {
  uint32_t size = code >> kKindBits;
  if (size == 0 || size > kMaxGczPackedBytes) return std::nullopt;
  return GczBlock{.size = size,
                  .kind = static_cast<GczBlockKind>(
                      code & ((uint32_t{1} << kKindBits) - 1))};
}

}  // namespace refold
