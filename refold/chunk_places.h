// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The numbers in the table of chunks (chunk_table.h): where the parts of its
// file are, and a chunk's places as the numbers that the table has of them, and
// back. That every chunk comes back, and that nothing which is accepted leads
// outside of the files, is proven (refold/core/proof/chunk_places_proof.cc).
#ifndef REFOLD_CHUNK_PLACES_H_
#define REFOLD_CHUNK_PLACES_H_

#include <cstdint>
#include <optional>

namespace refold {

// Few, as whoever wants one reads all of them. The list takes 2 bytes a chunk.
inline constexpr uint64_t kGroupChunks = 8;
// Two numbers of 8 bytes.
inline constexpr uint64_t kGroupPlaceBytes = 16;

struct ChunkTableLayout {
  // How many groups there are.
  uint64_t groups = 0;
  // Where the groups end and the list begins.
  uint64_t groups_end = 0;
};

// Of a table of `count` chunks behind records that end at `records_end`, with a
// list that ends at `list_end`. Nothing if they do not fit before that.
std::optional<ChunkTableLayout> LayoutOfChunks(uint64_t count,
                                               uint64_t records_end,
                                               uint64_t list_end);
// Where the list has the place of the group `index`, which is one of the
// layout's, but not the first.
uint64_t PlaceInList(const ChunkTableLayout &layout, uint64_t index);

// Up to where the chunks before one reach.
struct ChunkEnds {
  uint64_t packed = 0;
  // Of the last one alone.
  uint64_t contents = 0;
  uint64_t records = 0;
};

struct ChunkPlaces {
  // Its packed bytes and its record begin where those of the one before end.
  uint64_t packed_offset = 0;
  uint64_t packed_size = 0;
  uint64_t contents_offset = 0;
  uint64_t contents_size = 0;
  uint64_t record_offset = 0;
  uint64_t record_size = 0;
};

struct ChunkNumbers {
  // From the end of the contents of the one before it (DistanceOf).
  uint64_t distance = 0;
  uint64_t contents_size = 0;
  uint64_t packed_size = 0;
  uint64_t record_size = 0;
};

ChunkEnds EndsOf(const ChunkPlaces &chunk);
ChunkNumbers NumbersOf(const ChunkEnds &before, const ChunkPlaces &chunk);
// Nothing if a part of it ends beyond that of `most`, or if it packs nothing.
std::optional<ChunkPlaces> PlacesOf(const ChunkEnds &before,
                                    const ChunkEnds &most,
                                    const ChunkNumbers &numbers);

}  // namespace refold

#endif  // REFOLD_CHUNK_PLACES_H_
