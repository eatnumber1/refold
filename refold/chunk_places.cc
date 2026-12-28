// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chunk_places.h"

#include <cstdint>
#include <optional>

#include "refold/core/bytes.h"
#include "refold/core/encoding.h"

namespace refold {

std::optional<ChunkTableLayout> LayoutOfChunks(uint64_t count,
                                               uint64_t records_end,
                                               uint64_t list_end) {
  uint64_t groups = count / kGroupChunks + (count % kGroupChunks == 0 ? 0 : 1);
  // The first one is not in the list.
  uint64_t listed = groups == 0 ? 0 : groups - 1;
  if (listed > list_end / kGroupPlaceBytes) return std::nullopt;
  uint64_t groups_end = list_end - listed * kGroupPlaceBytes;
  if (records_end > groups_end) return std::nullopt;
  return ChunkTableLayout{.groups = groups, .groups_end = groups_end};
}

uint64_t PlaceInList(const ChunkTableLayout &layout, uint64_t index) {
  return layout.groups_end + (index - 1) * kGroupPlaceBytes;
}

ChunkEnds EndsOf(const ChunkPlaces &chunk) {
  return {.packed = chunk.packed_offset + chunk.packed_size,
          .contents = chunk.contents_offset + chunk.contents_size,
          .records = chunk.record_offset + chunk.record_size};
}

ChunkNumbers NumbersOf(const ChunkEnds &before, const ChunkPlaces &chunk) {
  return {.distance = DistanceOf(before.contents, chunk.contents_offset),
          .contents_size = chunk.contents_size,
          .packed_size = chunk.packed_size,
          .record_size = chunk.record_size};
}

std::optional<ChunkPlaces> PlacesOf(const ChunkEnds &before,
                                    const ChunkEnds &most,
                                    const ChunkNumbers &numbers) {
  ChunkPlaces chunk = {
      .packed_offset = before.packed,
      .packed_size = numbers.packed_size,
      .contents_offset = PlaceAt(before.contents, numbers.distance),
      .contents_size = numbers.contents_size,
      .record_offset = before.records,
      .record_size = numbers.record_size};
  if (chunk.packed_size == 0 ||
      !InRange(most.packed, chunk.packed_offset, chunk.packed_size) ||
      !InRange(most.contents, chunk.contents_offset, chunk.contents_size) ||
      !InRange(most.records, chunk.record_offset, chunk.record_size)) {
    return std::nullopt;
  }
  return chunk;
}

}  // namespace refold
