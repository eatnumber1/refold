// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One step of the table of blocks in a GCZ (gcz.h): a pointer as what the
// record keeps of it, and back. That every pointer comes back is proven
// (refold/core/proof/gcz_table_proof.cc).
#ifndef REFOLD_GCZ_TABLE_H_
#define REFOLD_GCZ_TABLE_H_

#include <cstdint>
#include <optional>

namespace refold {

// How a block of the file is made. Stored records have these numbers.
enum class GczBlockKind : uint8_t {
  // Packed by zlib, or the image's bytes with the bit that says so.
  kPacked = 0,
  kStored = 1,
  // In the rest, without that bit and with it.
  kOther = 2,
  kOtherStored = 3,
};

// Of a pointer, that the block is stored as it is.
inline constexpr uint64_t kGczStoredBit = uint64_t{1} << 63;
// Programs write blocks of 16 KiB to 2 MiB. A read costs one or two of them.
inline constexpr uint32_t kMaxGczBlockBytes = uint32_t{4} << 20;
// What does not pack may be a little longer than the block.
inline constexpr uint32_t kMaxGczPackedBytes = 2 * kMaxGczBlockBytes;

struct GczBlock {
  uint32_t size = 0;
  GczBlockKind kind = GczBlockKind::kPacked;
};

bool HasStoredBit(GczBlockKind kind);
// The kind of a block with the same pointer that is kept in the rest.
GczBlockKind InRest(GczBlockKind kind);

// The block that `pointer` says begins at `begin` and `next`, the pointer after
// it, says ends there. Nothing if it does not begin there, is empty or is too
// long.
std::optional<GczBlock> ReadGczBlock(uint64_t pointer, uint64_t next,
                                     uint64_t begin);
// The pointer of a block that begins at `begin`.
uint64_t MakeGczPointer(uint64_t begin, GczBlockKind kind);

// What the record has of a block. Nothing for a size that ReadGczBlock would
// not give.
uint32_t CodeGczBlock(GczBlock block);
std::optional<GczBlock> DecodeGczBlock(uint32_t code);

}  // namespace refold

#endif  // REFOLD_GCZ_TABLE_H_
